#include <locale.h>
/*
 * lsp.c -- Native Language Server Protocol (LSP) 3.17 client for NeoNano.
 *
 * Copyright (C) 2026 Oscar Alejandro Sánchez Lucero
 *
 * This file is part of NeoNano.
 *
 * NeoNano is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include "lsp.h"
#include "cJSON.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define LSP_MAX_MESSAGE_SIZE (10 * 1024 * 1024) /* 10 MB safety cap */
#define LSP_READ_CHUNK_SIZE  4096

typedef struct {
	pid_t pid;
	int to_server_fd;
	int from_server_fd;
	int next_request_id;
	int init_request_id;
	int completion_request_id;
	bool active;
	bool initialized;

	/* Dynamic accumulation buffer for non-blocking pipe reads */
	char *rx_buf;
	size_t rx_len;
	size_t rx_cap;

	/* Pending didOpen payload queued until InitializeResult arrives */
	char *pending_uri;
	char *pending_lang;
	char *pending_text;

	lsp_completion_list_t completions;
} lsp_state_t;

static lsp_state_t lsp = {
	.pid = -1,
	.to_server_fd = -1,
	.from_server_fd = -1,
	.next_request_id = 1,
	.init_request_id = -1,
	.completion_request_id = -1,
	.active = false,
	.initialized = false,
};

/* --- Helper: Build file:// URI from filesystem path --- */
static char *path_to_uri(const char *path)
{
	char resolved[4096];
	const char *target = path;

	if (realpath(path, resolved) != NULL)
		target = resolved;

	size_t len = strlen(target) + 8; /* "file://" + NUL */
	char *uri = malloc(len);
	if (!uri)
		return NULL;

	snprintf(uri, len, "file://%s", target);
	return uri;
}

/* --- Helper: Write all bytes reliably to pipe --- */
static bool write_all(int fd, const char *buf, size_t len)
{
	size_t written = 0;
	while (written < len) {
		ssize_t n = write(fd, buf + written, len - written);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		written += (size_t)n;
	}
	return true;
}

/* --- Frame and send a cJSON object according to th LSP 3.17 Base Protocol --- */
static bool lsp_send_json(cJSON *root)
{
	if (!lsp.active || lsp.to_server_fd < 0 || !root)
		return false;

	char *body = cJSON_PrintUnformatted(root);
	if (!body)
		return false;

	size_t body_len = strlen(body);
	char header[128];
	int header_len = snprintf(header, sizeof(header),
				  "Content-Length: %zu\r\n\r\n", body_len);

	bool ok = false;
	if (header_len > 0 && (size_t)header_len < sizeof(header)) {
		if (write_all(lsp.to_server_fd, header, (size_t)header_len) &&
		    write_all(lsp.to_server_fd, body, body_len)) {
			ok = true;
		}
	}

	free(body);
	return ok;
}

/* --- Send LSP 'initialized' notification (Spec 3.17 ,3.16.2) --- */
static void lsp_send_initialized(void)
{
	cJSON *msg = cJSON_CreateObject();
	cJSON *params = cJSON_CreateObject();
	if (!msg || !params) {
		cJSON_Delete(msg);
		cJSON_Delete(params);
		return;
	}

	cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
	cJSON_AddStringToObject(msg, "method", "initialized");
	cJSON_AddItemToObject(msg, "params", params);

	lsp_send_json(msg);
	cJSON_Delete(msg);
}

/* --- Send LSP 'initialize' request (Spec 3.17 ,3.16.1) --- */
static void lsp_send_initialize(const char *root_path)
{
	cJSON *msg = cJSON_CreateObject();
	cJSON *params = cJSON_CreateObject();
	cJSON *caps = cJSON_CreateObject();
	cJSON *general = cJSON_CreateObject();
	cJSON *encodings = cJSON_CreateArray();
	cJSON *text_doc = cJSON_CreateObject();
	cJSON *sync = cJSON_CreateObject();

	if (!msg || !params || !caps || !general || !encodings || !text_doc || !sync) {
		cJSON_Delete(msg);
		cJSON_Delete(params);
		cJSON_Delete(caps);
		cJSON_Delete(general);
		cJSON_Delete(encodings);
		cJSON_Delete(text_doc);
		cJSON_Delete(sync);
		return;
	}

	int id = lsp.next_request_id++;
	lsp.init_request_id = id;

	cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
	cJSON_AddNumberToObject(msg, "id", id);
	cJSON_AddStringToObject(msg, "method", "initialize");

	cJSON_AddNumberToObject(params, "processId", (double)getpid());

	char *root_uri = root_path ? path_to_uri(root_path) : NULL;
	if (root_uri) {
		cJSON_AddStringToObject(params, "rootUri", root_uri);
		free(root_uri);
	} else {
		cJSON_AddNullToObject(params, "rootUri");
	}

	/* Prefer UTF-8 byte offsets (LSP 3.17) to match GNU nano's current_x */
	cJSON_AddItemToArray(encodings, cJSON_CreateString("utf-8"));
	cJSON_AddItemToArray(encodings, cJSON_CreateString("utf-16"));
	cJSON_AddItemToObject(general, "positionEncodings", encodings);
	cJSON_AddItemToObject(caps, "general", general);

	cJSON_AddBoolToObject(sync, "dynamicRegistration", false);
	cJSON_AddItemToObject(text_doc, "synchronization", sync);
	cJSON_AddItemToObject(caps, "textDocument", text_doc);

	cJSON_AddItemToObject(params, "capabilities", caps);
	cJSON_AddItemToObject(msg, "params", params);

	lsp_send_json(msg);
	cJSON_Delete(msg);
}

/* --- Split command string by spaces into argv array for execvp --- */
static char **split_command(const char *cmd)
{
	char *copy = strdup(cmd);
	if (!copy)
		return NULL;

	size_t cap = 8;
	size_t count = 0;
	char **argv = malloc(cap * sizeof(char *));
	if (!argv) {
		free(copy);
		return NULL;
	}

	char *saveptr = NULL;
	char *tok = strtok_r(copy, " \t", &saveptr);
	while (tok) {
		if (count + 1 >= cap) {
			cap *= 2;
			char **tmp = realloc(argv, cap * sizeof(char *));
			if (!tmp) {
				for (size_t i = 0; i < count; i++)
					free(argv[i]);
				free(argv);
				free(copy);
				return NULL;
			}
			argv = tmp;
		}
		argv[count++] = strdup(tok);
		tok = strtok_r(NULL, " \t", &saveptr);
	}
	argv[count] = NULL;
	free(copy);

	if (count == 0) {
		free(argv);
		return NULL;
	}
	return argv;
}

bool lsp_start(const char *server_cmd, const char *root_path)
{
	if (lsp.active || !server_cmd || !*server_cmd)
		return false;

	char **argv = split_command(server_cmd);
	if (!argv)
		return false;

	int stdin_pipe[2];
	int stdout_pipe[2];

	if (pipe(stdin_pipe) < 0) {
		for (size_t i = 0; argv[i]; i++)
			free(argv[i]);
		free(argv);
		return false;
	}

	if (pipe(stdout_pipe) < 0) {
		close(stdin_pipe[0]);
		close(stdin_pipe[1]);
		for (size_t i = 0; argv[i]; i++)
			free(argv[i]);
		free(argv);
		return false;
	}

	pid_t pid = fork();
	if (pid < 0) {
		close(stdin_pipe[0]);
		close(stdin_pipe[1]);
		close(stdout_pipe[0]);
		close(stdout_pipe[1]);
		for (size_t i = 0; argv[i]; i++)
			free(argv[i]);
		free(argv);
		return false;
	}

	if (pid == 0) {
		/* Child process: wire pipes to stdin/stdout and silence stderr */
		dup2(stdin_pipe[0], STDIN_FILENO);
		dup2(stdout_pipe[1], STDOUT_FILENO);

		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) {
			dup2(devnull, STDERR_FILENO);
			close(devnull);
		}

		close(stdin_pipe[0]);
		close(stdin_pipe[1]);
		close(stdout_pipe[0]);
		close(stdout_pipe[1]);

		execvp(argv[0], argv);
		_exit(127);
	}

	/* Parent process */
	for (size_t i = 0; argv[i]; i++)
		free(argv[i]);
	free(argv);

	close(stdin_pipe[0]);
	close(stdout_pipe[1]);

	/* Make read end non-blocking for poll() integration in winio.c */
	int flags = fcntl(stdout_pipe[0], F_GETFL, 0);
	if (flags >= 0)
		fcntl(stdout_pipe[0], F_SETFL, flags | O_NONBLOCK);

	lsp.pid = pid;
	lsp.to_server_fd = stdin_pipe[1];
	lsp.from_server_fd = stdout_pipe[0];
	lsp.active = true;
	lsp.initialized = false;

	lsp_send_initialize(root_path);
	return true;
}

bool lsp_is_active(void)
{
	return lsp.active;
}

int lsp_get_read_fd(void)
{
	return lsp.active ? lsp.from_server_fd : -1;
}

/* --- Memory cleanup for completion items --- */
void lsp_clear_completions(void)
{
	for (size_t i = 0; i < lsp.completions.count; i++) {
		free(lsp.completions.items[i].label);
		free(lsp.completions.items[i].insert_text);
		free(lsp.completions.items[i].detail);
	}
	free(lsp.completions.items);
	lsp.completions.items = NULL;
	lsp.completions.count = 0;
	lsp.completions.capacity = 0;
}

const lsp_completion_list_t *lsp_get_completions(void)
{
	return &lsp.completions;
}

/* --- Internal helper to send textDocument/didOpen --- */
static void send_did_open_now(const char *uri, const char *lang_id, const char *text)
{
	cJSON *msg = cJSON_CreateObject();
	cJSON *params = cJSON_CreateObject();
	cJSON *doc = cJSON_CreateObject();

	if (!msg || !params || !doc) {
		cJSON_Delete(msg);
		cJSON_Delete(params);
		cJSON_Delete(doc);
		return;
	}

	cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
	cJSON_AddStringToObject(msg, "method", "textDocument/didOpen");

	cJSON_AddStringToObject(doc, "uri", uri);
	cJSON_AddStringToObject(doc, "languageId", lang_id ? lang_id : "plaintext");
	cJSON_AddNumberToObject(doc, "version", 1);
	cJSON_AddStringToObject(doc, "text", text ? text : "");

	cJSON_AddItemToObject(params, "textDocument", doc);
	cJSON_AddItemToObject(msg, "params", params);

	lsp_send_json(msg);
	cJSON_Delete(msg);
}

void lsp_did_open(const char *filepath, const char *lang_id, const char *text)
{
	if (!lsp.active || !filepath)
		return;

	char *uri = path_to_uri(filepath);
	if (!uri)
		return;

	if (lsp.initialized) {
		send_did_open_now(uri, lang_id, text);
		free(uri);
		return;
	}

	/* Queue until InitializeResult arrives (LSP 3.17 lifecycle rule) */
	free(lsp.pending_uri);
	free(lsp.pending_lang);
	free(lsp.pending_text);

	lsp.pending_uri = uri;
	lsp.pending_lang = strdup(lang_id ? lang_id : "plaintext");
	lsp.pending_text = strdup(text ? text : "");
}

void lsp_did_change(const char *filepath, int version, const char *full_text)
{
	if (!lsp.active || !lsp.initialized || !filepath)
		return;

	char *uri = path_to_uri(filepath);
	if (!uri)
		return;

	cJSON *msg = cJSON_CreateObject();
	cJSON *params = cJSON_CreateObject();
	cJSON *doc = cJSON_CreateObject();
	cJSON *changes = cJSON_CreateArray();
	cJSON *change_obj = cJSON_CreateObject();

	if (!msg || !params || !doc || !changes || !change_obj) {
		cJSON_Delete(msg);
		cJSON_Delete(params);
		cJSON_Delete(doc);
		cJSON_Delete(changes);
		cJSON_Delete(change_obj);
		free(uri);
		return;
	}

	cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
	cJSON_AddStringToObject(msg, "method", "textDocument/didChange");

	cJSON_AddStringToObject(doc, "uri", uri);
	cJSON_AddNumberToObject(doc, "version", version);
	cJSON_AddItemToObject(params, "textDocument", doc);

	cJSON_AddStringToObject(change_obj, "text", full_text ? full_text : "");
	cJSON_AddItemToArray(changes, change_obj);
	cJSON_AddItemToObject(params, "contentChanges", changes);

	cJSON_AddItemToObject(msg, "params", params);

	lsp_send_json(msg);
	cJSON_Delete(msg);
	free(uri);
}

void lsp_request_completion(const char *filepath, size_t line, size_t character)
{
	if (!lsp.active || !lsp.initialized || !filepath)
		return;

	char *uri = path_to_uri(filepath);
	if (!uri)
		return;

	cJSON *msg = cJSON_CreateObject();
	cJSON *params = cJSON_CreateObject();
	cJSON *doc = cJSON_CreateObject();
	cJSON *pos = cJSON_CreateObject();

	if (!msg || !params || !doc || !pos) {
		cJSON_Delete(msg);
		cJSON_Delete(params);
		cJSON_Delete(doc);
		cJSON_Delete(pos);
		free(uri);
		return;
	}

	int id = lsp.next_request_id++;
	lsp.completion_request_id = id;

	cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
	cJSON_AddNumberToObject(msg, "id", id);
	cJSON_AddStringToObject(msg, "method", "textDocument/completion");

	cJSON_AddStringToObject(doc, "uri", uri);
	cJSON_AddItemToObject(params, "textDocument", doc);

	cJSON_AddNumberToObject(pos, "line", (double)line);
	cJSON_AddNumberToObject(pos, "character", (double)character);
	cJSON_AddItemToObject(params, "position", pos);

	cJSON_AddItemToObject(msg, "params", params);

	lsp_send_json(msg);
	cJSON_Delete(msg);
	free(uri);
}

/* --- Parse CompletionItem array into internal list --- */
static void parse_completion_items(const cJSON *items_array)
{
	lsp_clear_completions();

	if (!cJSON_IsArray(items_array))
		return;

	int total = cJSON_GetArraySize(items_array);
	if (total <= 0)
		return;

	size_t cap = (size_t)total;
	lsp.completions.items = calloc(cap, sizeof(lsp_completion_item_t));
	if (!lsp.completions.items)
		return;
	lsp.completions.capacity = cap;

	const cJSON *entry = NULL;
	cJSON_ArrayForEach(entry, items_array) {
		const cJSON *label = cJSON_GetObjectItemCaseSensitive(entry, "label");
		if (!cJSON_IsString(label) || !label->valuestring)
			continue;

		const cJSON *insert = cJSON_GetObjectItemCaseSensitive(entry, "insertText");
		const cJSON *detail = cJSON_GetObjectItemCaseSensitive(entry, "detail");
		const cJSON *kind = cJSON_GetObjectItemCaseSensitive(entry, "kind");

		lsp_completion_item_t *dst = &lsp.completions.items[lsp.completions.count];
		dst->label = strdup(label->valuestring);
		dst->insert_text = (cJSON_IsString(insert) && insert->valuestring)
				   ? strdup(insert->valuestring) : NULL;
		dst->detail = (cJSON_IsString(detail) && detail->valuestring)
			      ? strdup(detail->valuestring) : NULL;
		dst->kind = cJSON_IsNumber(kind) ? kind->valueint : 0;

		if (dst->label)
			lsp.completions.count++;
	}
}

/* --- Dispatch a complete JSON-RPC message received from server --- */
static void handle_json_message(const char *json_str)
{
	char *old_loc = setlocale(LC_NUMERIC, NULL);
	char *saved_loc = old_loc ? strdup(old_loc) : NULL;
	setlocale(LC_NUMERIC, "C");
	cJSON *root = cJSON_Parse(json_str);
	if (saved_loc) {
		setlocale(LC_NUMERIC, saved_loc);
		free(saved_loc);
	}
	if (!root)
		return;

	const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
	const cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result");

	if (cJSON_IsNumber(id) && result) {
		if (id->valueint == lsp.init_request_id) {
			lsp.initialized = true;
			lsp_send_initialized();

			if (lsp.pending_uri) {
				send_did_open_now(lsp.pending_uri, lsp.pending_lang,
						  lsp.pending_text);
				free(lsp.pending_uri);
				free(lsp.pending_lang);
				free(lsp.pending_text);
				lsp.pending_uri = NULL;
				lsp.pending_lang = NULL;
				lsp.pending_text = NULL;
			}
		} else if (id->valueint == lsp.completion_request_id) {
			/* Result can be CompletionItem[] or CompletionList { items: [] } */
			if (cJSON_IsArray(result)) {
				parse_completion_items(result);
			} else if (cJSON_IsObject(result)) {
				const cJSON *items = cJSON_GetObjectItemCaseSensitive(result, "items");
				parse_completion_items(items);
			}
		}
	}

	cJSON_Delete(root);
}

/* --- Non-blocking read and Content-Length frame extraction --- */
void lsp_process_incoming(void)
{
	if (!lsp.active || lsp.from_server_fd < 0)
		return;

	char tmp[LSP_READ_CHUNK_SIZE];
	for (;;) {
		ssize_t n = read(lsp.from_server_fd, tmp, sizeof(tmp));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			lsp_shutdown();
			return;
		}
		if (n == 0) {
			/* Server closed stdout */
			lsp_shutdown();
			return;
		}

		if (lsp.rx_len + (size_t)n + 1 > LSP_MAX_MESSAGE_SIZE) {
			/* Guard against runaway memory usage */
			lsp.rx_len = 0;
			continue;
		}

		if (lsp.rx_len + (size_t)n + 1 > lsp.rx_cap) {
			size_t new_cap = lsp.rx_cap ? lsp.rx_cap * 2 : 8192;
			while (new_cap < lsp.rx_len + (size_t)n + 1)
				new_cap *= 2;
			char *new_buf = realloc(lsp.rx_buf, new_cap);
			if (!new_buf)
				return;
			lsp.rx_buf = new_buf;
			lsp.rx_cap = new_cap;
		}

		memcpy(lsp.rx_buf + lsp.rx_len, tmp, (size_t)n);
		lsp.rx_len += (size_t)n;
		lsp.rx_buf[lsp.rx_len] = '\0';
	}

	/* Extract all complete Content-Length frames available in rx_buf */
	while (lsp.rx_len > 0) {
		char *header_end = strstr(lsp.rx_buf, "\r\n\r\n");
		if (!header_end)
			break;

		size_t header_len = (size_t)(header_end - lsp.rx_buf) + 4;
		char *cl = strstr(lsp.rx_buf, "Content-Length:");
		if (!cl || cl > header_end) {
			/* Malformed frame: discard header */
			memmove(lsp.rx_buf, lsp.rx_buf + header_len, lsp.rx_len - header_len + 1);
			lsp.rx_len -= header_len;
			continue;
		}

		long content_len = strtol(cl + 15, NULL, 10);
		if (content_len <= 0 || content_len > LSP_MAX_MESSAGE_SIZE) {
			memmove(lsp.rx_buf, lsp.rx_buf + header_len, lsp.rx_len - header_len + 1);
			lsp.rx_len -= header_len;
			continue;
		}

		size_t total_frame = header_len + (size_t)content_len;
		if (lsp.rx_len < total_frame)
			break; /* Wait for remaining payload bytes */

		char *payload = malloc((size_t)content_len + 1);
		if (payload) {
			memcpy(payload, lsp.rx_buf + header_len, (size_t)content_len);
			payload[content_len] = '\0';
			handle_json_message(payload);
			free(payload);
		}

		memmove(lsp.rx_buf, lsp.rx_buf + total_frame, lsp.rx_len - total_frame + 1);
		lsp.rx_len -= total_frame;
	}
}

void lsp_shutdown(void)
{
	if (!lsp.active)
		return;

	if (lsp.initialized && lsp.to_server_fd >= 0) {
		cJSON *shut = cJSON_CreateObject();
		if (shut) {
			cJSON_AddStringToObject(shut, "jsonrpc", "2.0");
			cJSON_AddNumberToObject(shut, "id", lsp.next_request_id++);
			cJSON_AddStringToObject(shut, "method", "shutdown");
			lsp_send_json(shut);
			cJSON_Delete(shut);
		}

		cJSON *exit_msg = cJSON_CreateObject();
		if (exit_msg) {
			cJSON_AddStringToObject(exit_msg, "jsonrpc", "2.0");
			cJSON_AddStringToObject(exit_msg, "method", "exit");
			lsp_send_json(exit_msg);
			cJSON_Delete(exit_msg);
		}
	}

	if (lsp.to_server_fd >= 0)
		close(lsp.to_server_fd);
	if (lsp.from_server_fd >= 0)
		close(lsp.from_server_fd);

	if (lsp.pid > 0) {
		int status = 0;
		bool exited = false;
		for (int i = 0; i < 10; i++) {
			if (waitpid(lsp.pid, &status, WNOHANG) == lsp.pid) {
				exited = true;
				break;
			}
			usleep(10000); /* Give server up to 100ms to exit cleanly */
		}
		if (!exited) {
			kill(lsp.pid, SIGTERM);
			waitpid(lsp.pid, NULL, 0);
		}
	}

	free(lsp.rx_buf);
	free(lsp.pending_uri);
	free(lsp.pending_lang);
	free(lsp.pending_text);
	lsp_clear_completions();

	memset(&lsp, 0, sizeof(lsp));
	lsp.pid = -1;
	lsp.to_server_fd = -1;
	lsp.from_server_fd = -1;
	lsp.next_request_id = 1;
}
