/*
 * lsp.h -- Native Language Server Protocol (LSP) client for NeoNano.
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

#ifndef NEONANO_LSP_H
#define NEONANO_LSP_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct lsp_completion_item {
	char *label;
	char *insert_text;
	char *detail;
	int kind;
} lsp_completion_item_t;

typedef struct lsp_completion_list {
	lsp_completion_item_t *items;
	size_t count;
	size_t capacity;
} lsp_completion_list_t;

/* Lifecycle (Production & Test Injection) */
bool lsp_start(const char *server_cmd, const char *root_path);
bool lsp_start_with_fds(int to_server_fd, int from_server_fd, pid_t pid, const char *root_path);
void lsp_shutdown(void);

/* State & Diagnostics */
bool lsp_is_active(void);
bool lsp_is_initialized(void);
const char *lsp_get_last_error(void);

/* Document Synchronization */
void lsp_did_open(const char *filepath, const char *lang_id, const char *text);
void lsp_did_change(const char *filepath, int version, const char *full_text);
void lsp_did_close(const char *filepath);

/* Completions */
int lsp_request_completion(const char *filepath, size_t line, size_t character);
int lsp_get_read_fd(void);
void lsp_process_incoming(void);

const lsp_completion_list_t *lsp_get_completions(void);
void lsp_clear_completions(void);

#endif /* NEONANO_LSP_H */
