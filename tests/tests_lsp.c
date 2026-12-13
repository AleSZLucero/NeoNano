/*
 * test_lsp.c -- Unit & protocol test suite for NeoNano's LSP 3.17 client.
 *
 * Copyright (C) 2026 Oscar Alejandro Sánchez Lucero
 */

#include "../src/modules/lsp/lsp.h"
#include "../src/modules/json/cJSON.h"

#include <assert.h>
#include <fcntl.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* --- Test Harness Helpers --- */

typedef struct {
	int client_to_server[2]; /* client writes, mock server reads [0] */
	int server_to_client[2]; /* mock server writes, client reads [0] */
} mock_transport_t;

static void transport_init(mock_transport_t *t)
{
	assert(pipe(t->client_to_server) == 0);
	assert(pipe(t->server_to_client) == 0);

	/* Make server read end non-blocking so tests never hang on missing messages */
	int flags = fcntl(t->client_to_server[0], F_GETFL, 0);
	assert(flags >= 0);
	assert(fcntl(t->client_to_server[0], F_SETFL, flags | O_NONBLOCK) == 0);
}

static void transport_close_server_ends(mock_transport_t *t)
{
	if (t->client_to_server[0] >= 0) {
		close(t->client_to_server[0]);
		t->client_to_server[0] = -1;
	}
	if (t->server_to_client[1] >= 0) {
		close(t->server_to_client[1]);
		t->server_to_client[1] = -1;
	}
}

/* Mock server sends a framed JSON-RPC message to the LSP client */
static void mock_server_send(mock_transport_t *t, const char *json_body, bool lowercase_header)
{
	char header[128];
	const char *fmt = lowercase_header
			  ? "content-length: %zu\r\n\r\n"
			  : "Content-Length: %zu\r\n\r\n";
	int hlen = snprintf(header, sizeof(header), fmt, strlen(json_body));
	assert(hlen > 0);
	assert(write(t->server_to_client[1], header, (size_t)hlen) == hlen);
	assert(write(t->server_to_client[1], json_body, strlen(json_body)) == (ssize_t)strlen(json_body));
}

/* Mock server reads one framed JSON-RPC message sent by the LSP client */
static cJSON *mock_server_recv_json(mock_transport_t *t)
{
	char buf[8192];
	size_t total = 0;

	while (total < sizeof(buf) - 1) {
		ssize_t n = read(t->client_to_server[0], buf + total, sizeof(buf) - 1 - total);
		if (n > 0) {
			total += (size_t)n;
			buf[total] = '\0';

			char *hdr_end = strstr(buf, "\r\n\r\n");
			if (hdr_end) {
				char *cl = strstr(buf, "Content-Length:");
				assert(cl != NULL);
				long body_len = strtol(cl + 15, NULL, 10);
				size_t hdr_len = (size_t)(hdr_end - buf) + 4;
				if (total >= hdr_len + (size_t)body_len) {
					char *body = strndup(buf + hdr_len, (size_t)body_len);
					cJSON *parsed = cJSON_Parse(body);
					free(body);
					return parsed;
				}
			}
		} else {
			usleep(5000);
		}
	}
	return NULL;
}

/* --- Individual Tests --- */

static void test_handshake_and_queued_did_open(void)
{
	printf("[TEST 1] Handshake initialize -> initialized + queued didOpen... ");
	fflush(stdout);

	mock_transport_t t;
	transport_init(&t);

	assert(lsp_start_with_fds(t.client_to_server[1], t.server_to_client[0], -1, "/tmp"));
	assert(lsp_is_active());
	assert(!lsp_is_initialized());

	/* Client must have sent 'initialize' with id=1 */
	cJSON *init_req = mock_server_recv_json(&t);
	assert(init_req != NULL);
	cJSON *method = cJSON_GetObjectItemCaseSensitive(init_req, "method");
	cJSON *id = cJSON_GetObjectItemCaseSensitive(init_req, "id");
	assert(cJSON_IsString(method) && strcmp(method->valuestring, "initialize") == 0);
	assert(cJSON_IsNumber(id) && id->valueint == 1);
	cJSON_Delete(init_req);

	/* Queue didOpen BEFORE InitializeResult arrives */
	lsp_did_open("/tmp/hello.c", "c", "int main(void) { return 0; }");

	/* Server replies to initialize */
	mock_server_send(&t, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"capabilities\":{}}}", false);
	lsp_process_incoming();

	assert(lsp_is_initialized());

	/* Client must now send 'initialized' followed immediately by queued 'didOpen' */
	cJSON *msg1 = mock_server_recv_json(&t);
	assert(msg1 != NULL);
	assert(strcmp(cJSON_GetObjectItemCaseSensitive(msg1, "method")->valuestring, "initialized") == 0);
	cJSON_Delete(msg1);

	cJSON *msg2 = mock_server_recv_json(&t);
	assert(msg2 != NULL);
	assert(strcmp(cJSON_GetObjectItemCaseSensitive(msg2, "method")->valuestring, "textDocument/didOpen") == 0);
	cJSON *params = cJSON_GetObjectItemCaseSensitive(msg2, "params");
	cJSON *td = cJSON_GetObjectItemCaseSensitive(params, "textDocument");
	assert(strcmp(cJSON_GetObjectItemCaseSensitive(td, "languageId")->valuestring, "c") == 0);
	cJSON_Delete(msg2);

	lsp_shutdown();
	transport_close_server_ends(&t);
	assert(!lsp_is_active());
	printf("OK\n");
}

static void test_completions_textedit_and_snippet_cleaning(void)
{
	printf("[TEST 2] Completions (textEdit priority + snippet cleaning)... ");
	fflush(stdout);

	mock_transport_t t;
	transport_init(&t);
	assert(lsp_start_with_fds(t.client_to_server[1], t.server_to_client[0], -1, "/tmp"));

	cJSON *init_req = mock_server_recv_json(&t);
	cJSON_Delete(init_req);
	mock_server_send(&t, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"capabilities\":{}}}", false);
	lsp_process_incoming();
	cJSON_Delete(mock_server_recv_json(&t)); /* consume 'initialized' */

	int req_id = lsp_request_completion("/tmp/hello.c", 0, 3);
	assert(req_id == 2);
	cJSON_Delete(mock_server_recv_json(&t)); /* consume completion request */

	const char *comp_resp =
		"{"
		"  \"jsonrpc\": \"2.0\","
		"  \"id\": 2,"
		"  \"result\": {"
		"    \"isIncomplete\": false,"
		"    \"items\": ["
		"      {"
		"        \"label\": \"printf(const char *, ...)\","
		"        \"insertText\": \"printf_fallback\","
		"        \"textEdit\": { \"newText\": \"printf(${1:fmt})\" },"
		"        \"kind\": 3"
		"      },"
		"      {"
		"        \"label\": \"puts\","
		"        \"insertText\": \"puts$0\","
		"        \"kind\": 3"
		"      }"
		"    ]"
		"  }"
		"}";

	mock_server_send(&t, comp_resp, false);
	lsp_process_incoming();

	const lsp_completion_list_t *list = lsp_get_completions();
	assert(list != NULL);
	assert(list->count == 2);
	assert(strcmp(list->items[0].insert_text, "printf(") == 0);
	assert(strcmp(list->items[1].insert_text, "puts") == 0);

	lsp_shutdown();
	transport_close_server_ends(&t);
	printf("OK\n");
}

static void test_comma_decimal_locale_safety(void)
{
	printf("[TEST 3] Comma-decimal locale safety (es_SV / es_ES)... ");
	fflush(stdout);

	/* Force a comma-decimal locale if installed on system */
	setlocale(LC_NUMERIC, "es_SV.UTF-8");
	if (strcmp(setlocale(LC_NUMERIC, NULL), "es_SV.UTF-8") != 0)
		setlocale(LC_NUMERIC, "es_ES.UTF-8");

	mock_transport_t t;
	transport_init(&t);
	assert(lsp_start_with_fds(t.client_to_server[1], t.server_to_client[0], -1, "/tmp"));
	cJSON_Delete(mock_server_recv_json(&t));

	/* Server sends floating-point numbers in JSON */
	mock_server_send(&t, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"score\":1.5,\"capabilities\":{}}}", false);
	lsp_process_incoming();

	assert(lsp_is_initialized());

	setlocale(LC_NUMERIC, "C");
	lsp_shutdown();
	transport_close_server_ends(&t);
	printf("OK\n");
}

static void test_fragmented_frames_and_lowercase_headers(void)
{
	printf("[TEST 4] Fragmented pipe reads + lowercase Content-Length... ");
	fflush(stdout);

	mock_transport_t t;
	transport_init(&t);
	assert(lsp_start_with_fds(t.client_to_server[1], t.server_to_client[0], -1, "/tmp"));
	cJSON_Delete(mock_server_recv_json(&t));

	const char *part1 = "content-length: 51\r\n\r\n{\"jsonrpc\":\"2.0\",";
	const char *part2 = "\"id\":1,\"result\":{\"capabilities\":{}}}";

	assert(write(t.server_to_client[1], part1, strlen(part1)) == (ssize_t)strlen(part1));
	lsp_process_incoming();
	assert(!lsp_is_initialized()); /* Incomplete frame must wait */

	assert(write(t.server_to_client[1], part2, strlen(part2)) == (ssize_t)strlen(part2));
	lsp_process_incoming();
	assert(lsp_is_initialized()); /* Complete frame now parsed */

	cJSON_Delete(mock_server_recv_json(&t));
	lsp_shutdown();
	transport_close_server_ends(&t);
	printf("OK\n");
}

static void test_jsonrpc_error_and_did_close(void)
{
	printf("[TEST 5] JSON-RPC error capture + didClose notification... ");
	fflush(stdout);

	mock_transport_t t;
	transport_init(&t);
	assert(lsp_start_with_fds(t.client_to_server[1], t.server_to_client[0], -1, "/tmp"));
	cJSON_Delete(mock_server_recv_json(&t));

	mock_server_send(&t, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"capabilities\":{}}}", false);
	lsp_process_incoming();
	cJSON_Delete(mock_server_recv_json(&t));

	assert(lsp_request_completion("/tmp/hello.c", 10, 5) == 2);
	cJSON_Delete(mock_server_recv_json(&t));

	mock_server_send(&t, "{\"jsonrpc\":\"2.0\",\"id\":2,\"error\":{\"code\":-32601,\"message\":\"Method not found\"}}", false);
	lsp_process_incoming();

	assert(lsp_get_last_error() != NULL);
	assert(strcmp(lsp_get_last_error(), "Method not found") == 0);

	lsp_did_close("/tmp/hello.c");
	cJSON *close_msg = mock_server_recv_json(&t);
	assert(close_msg != NULL);
	assert(strcmp(cJSON_GetObjectItemCaseSensitive(close_msg, "method")->valuestring, "textDocument/didClose") == 0);
	cJSON_Delete(close_msg);

	lsp_shutdown();
	transport_close_server_ends(&t);
	printf("OK\n");
}

int main(void)
{
	printf("=== NeoNano LSP Client Test Suite ===\n");
	test_handshake_and_queued_did_open();
	test_completions_textedit_and_snippet_cleaning();
	test_comma_decimal_locale_safety();
	test_fragmented_frames_and_lowercase_headers();
	test_jsonrpc_error_and_did_close();
	printf("=== ALL 5 TESTS PASSED ===\n");
	return 0;
}
