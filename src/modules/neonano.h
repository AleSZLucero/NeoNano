/*
 * neonano.h -- Bridge between GNU nano's buffer/UI and NeoNano modules.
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

#ifndef NEONANO_BRIDGE_H
#define NEONANO_BRIDGE_H

#include <stdbool.h>

/* Lifecycle hooks called from nano.c */
void neonano_init_buffer(void);
void neonano_shutdown(void);

/* Sync and completion triggers */
void neonano_notify_change(void);
void neonano_trigger_completion(void);

/* UI popup rendering and key interception (returns true if key was consumed) */
bool neonano_handle_popup_key(int key);
void neonano_draw_popup(void);

#endif /* NEONANO_BRIDGE_H */
