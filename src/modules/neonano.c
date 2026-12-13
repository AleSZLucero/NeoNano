/*
 * neonano.c -- Bridge between GNU nano's buffer/UI and NeoNano modules.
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

#include <poll.h>
#include "neonano.h"
#include "lsp/lsp.h"
#include "../nano/prototypes.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int doc_version = 1;
static size_t last_sent_hash = 0;
static bool completion_active = false;
static size_t completion_idx = 0;
static size_t completion_start_x = 0;
static size_t completion_inserted_len = 0;

static char *serialize_openfile(void)
{
	if (!openfile || !openfile->filetop)
		return strdup("");

	size_t total_len = 0;
	for (linestruct *line = openfile->filetop; line != NULL; line = line->next)
		total_len += strlen(line->data) + 1;

	char *buf = malloc(total_len + 1);
	if (!buf)
		return NULL;

	size_t offset = 0;
	for (linestruct *line = openfile->filetop; line != NULL; line = line->next) {
		size_t len = strlen(line->data);
		memcpy(buf + offset, line->data, len);
		offset += len;
		if (line->next != NULL)
			buf[offset++] = '\n';
	}
	buf[offset] = '\0';
	return buf;
}

static const char *detect_server_command(const char *filename)
{
	if (!filename)
		return NULL;
	const char *ext = strrchr(filename, '.');
	if (!ext)
		return NULL;

	if (strcmp(ext, ".c") == 0 || strcmp(ext, ".h") == 0 ||
	    strcmp(ext, ".cpp") == 0 || strcmp(ext, ".hpp") == 0)
		return "clangd";
	if (strcmp(ext, ".py") == 0)
		return "pyright-langserver --stdio";
	if (strcmp(ext, ".rs") == 0)
		return "rust-analyzer";
	if (strcmp(ext, ".go") == 0)
		return "gopls";
	return NULL;
}

static const char *detect_language_id(const char *filename)
{
	if (openfile && openfile->syntax && openfile->syntax->name)
		return openfile->syntax->name;

	if (!filename)
		return "plaintext";

	const char *ext = strrchr(filename, '.');
	if (!ext)
		return "plaintext";

	if (strcmp(ext, ".c") == 0 || strcmp(ext, ".h") == 0)
		return "c";
	if (strcmp(ext, ".cpp") == 0 || strcmp(ext, ".hpp") == 0)
		return "cpp";
	if (strcmp(ext, ".py") == 0)
		return "python";
	if (strcmp(ext, ".rs") == 0)
		return "rust";
	if (strcmp(ext, ".go") == 0)
		return "go";
	return "plaintext";
}

static size_t hash_buffer(const char *s)
{
	size_t h = 5381;
	while (*s)
		h = ((h << 5) + h) + (unsigned char)(*s++);
	return h;
}

void neonano_init_buffer(void)
{
	if (!openfile || !openfile->filename || openfile->filename[0] == '\0')
		return;

	const char *cmd = detect_server_command(openfile->filename);
	if (!cmd)
		return;

	char cwd[4096];
	const char *root = getcwd(cwd, sizeof(cwd)) ? cwd : ".";

	if (!lsp_is_active() && !lsp_start(cmd, root))
		return;

	/* Wait briefly for initialize handshake so didOpen goes right away */
	int fd = lsp_get_read_fd();
	if (fd >= 0) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		if (poll(&pfd, 1, 150) > 0 && (pfd.revents & POLLIN))
			lsp_process_incoming();
	}

	doc_version = 1;
	last_sent_hash = 0;

	char *text = serialize_openfile();
	if (text) {
		last_sent_hash = hash_buffer(text);
		lsp_did_open(openfile->filename, detect_language_id(openfile->filename), text);
		free(text);
	}
}

void neonano_shutdown(void)
{
	completion_active = false;
	if (lsp_is_active() && openfile && openfile->filename && openfile->filename[0] != '\0')
		lsp_did_close(openfile->filename);
	lsp_shutdown();
}

void neonano_notify_change(void)
{
	if (!lsp_is_active() || !openfile || !openfile->filename[0])
		return;

	char *text = serialize_openfile();
	if (text) {
		size_t h = hash_buffer(text);
		if (h != last_sent_hash) {
			last_sent_hash = h;
			doc_version++;
			lsp_did_change(openfile->filename, doc_version, text);
		}
		free(text);
	}
}

static void replace_range_with_word(size_t start_x, size_t replace_len, const char *word)
{
	linestruct *line = openfile->current;
	size_t word_len = strlen(word);
	size_t old_len = strlen(line->data);
	size_t new_len = old_len - replace_len + word_len;

	char *new_data = nmalloc(new_len + 1);
	memcpy(new_data, line->data, start_x);
	memcpy(new_data + start_x, word, word_len);
	memcpy(new_data + start_x + word_len, line->data + start_x + replace_len,
	       old_len - (start_x + replace_len) + 1);

	free(line->data);
	line->data = new_data;
	openfile->current_x = start_x + word_len;
	openfile->totsize = openfile->totsize - replace_len + word_len;
	completion_inserted_len = word_len;
	set_modified();
}

static void apply_current_candidate(void)
{
	const lsp_completion_list_t *list = lsp_get_completions();
	if (!list || list->count == 0)
		return;

	const lsp_completion_item_t *item = &list->items[completion_idx];
	const char *word = item->insert_text ? item->insert_text : item->label;
	if (!word)
		return;

	replace_range_with_word(completion_start_x, completion_inserted_len, word);

	/* Show preview of candidates in the bottom status bar */
	size_t next_idx = (completion_idx + 1) % list->count;
	const char *next_word = list->items[next_idx].insert_text
				? list->items[next_idx].insert_text
				: list->items[next_idx].label;

	statusline(INFO, "LSP [%zu/%zu]: %s  (Tab/Ctrl+P: next: %s)",
		   completion_idx + 1, list->count, word, next_word ? next_word : "");
}

void neonano_trigger_completion(void)
{
	if (!lsp_is_active()) {
		statusline(ALERT, "LSP: no activo");
		return;
	}

	const lsp_completion_list_t *list = lsp_get_completions();

	/* If already cycling completions on the same spot, advance to next item! */
	if (completion_active && list && list->count > 0 &&
	    openfile->current_x == completion_start_x + completion_inserted_len) {
		completion_idx = (completion_idx + 1) % list->count;
		apply_current_candidate();
		return;
	}

	/* Drain pending handshake responses before sending completion */
	{
		int fd0 = lsp_get_read_fd();
		if (fd0 >= 0) {
			struct pollfd p0 = { .fd = fd0, .events = POLLIN };
			if (poll(&p0, 1, 400) > 0 && (p0.revents & POLLIN))
				lsp_process_incoming();
		}
	}

	if (!lsp_is_initialized()) {
		statusline(NOTICE, "LSP: inicializando servidor...");
		return;
	}

	neonano_notify_change();

	size_t line = (openfile->current->lineno > 0) ? (size_t)(openfile->current->lineno - 1) : 0;
	size_t col = openfile->current_x;

	/* Find start of current identifier prefix */
	size_t start_x = col;
	while (start_x > 0) {
		char c = openfile->current->data[start_x - 1];
		if (isalnum((unsigned char)c) || c == '_')
			start_x--;
		else
			break;
	}

	lsp_clear_completions();
	completion_active = false;
	completion_idx = 0;
	completion_start_x = start_x;
	completion_inserted_len = col - start_x;

	if (lsp_request_completion(openfile->filename, line, col) < 0) {
		statusline(ALERT, "LSP: error al solicitar completado");
		return;
	}

	int fd = lsp_get_read_fd();
	if (fd >= 0) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		for (int i = 0; i < 50; i++) {
			if (poll(&pfd, 1, 50) > 0 && (pfd.revents & POLLIN)) {
				lsp_process_incoming();
				if (lsp_get_completions()->count > 0 || lsp_get_last_error() != NULL)
					break;
			}
		}
	}

	const char *err = lsp_get_last_error();
	if (err) {
		statusline(ALERT, "LSP error: %s", err);
		return;
	}

	list = lsp_get_completions();
	if (!list || list->count == 0) {
		/* Wait briefly for clangd cold preamble build and retry once automatically */
		usleep(350000);
		if (lsp_request_completion(openfile->filename, line, col) >= 0 && fd >= 0) {
			struct pollfd pfd = { .fd = fd, .events = POLLIN };
			for (int i = 0; i < 20; i++) {
				if (poll(&pfd, 1, 50) > 0 && (pfd.revents & POLLIN)) {
					lsp_process_incoming();
					if (lsp_get_completions()->count > 0)
						break;
				}
			}
		}
		list = lsp_get_completions();
	}

	if (!list || list->count == 0) {
		statusline(NOTICE, "LSP: sin sugerencias");
		return;
	}

	/* Prefer non-macro items (like printf) over all-caps macros (PRId16) if available */
	for (size_t i = 0; i < list->count; i++) {
		const char *w = list->items[i].insert_text ? list->items[i].insert_text : list->items[i].label;
		if (w && islower((unsigned char)w[0])) {
			completion_idx = i;
			break;
		}
	}

	completion_active = true;
	apply_current_candidate();
}

bool neonano_handle_popup_key(int key)
{
	if (!completion_active)
		return false;

	if (key == '\t' || key == 16) {
		neonano_trigger_completion();
		return true;
	}

	/* Any other key accepts current completion and resets cycle state */
	completion_active = false;
	return false;
}

void neonano_draw_popup(void)
{
	/* Inline completion uses statusline() directly; no floating window needed */
}
