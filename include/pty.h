/*
 * TermmiK
 * Copyright (C) 2026 SfymmiK
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef PTY_H
#define PTY_H

#include <sys/types.h>

int pty_spawn(int *master_fd, pid_t *pid, int rows, int cols, char *const *exec_argv);
ssize_t pty_read(int fd, char *buf, size_t count);
ssize_t pty_write(int fd, const char *buf, size_t count);
void pty_resize(int fd, int rows, int cols);

#endif
