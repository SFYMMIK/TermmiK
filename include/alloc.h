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

#ifndef ALLOC_H
#define ALLOC_H

#include <stddef.h>
#include <unistd.h>

// TermmiK's mmap-backed allocator: 16-byte aligned payloads, empty chunks
// returned to the OS, thread-safe. A pointer that is not from this heap (or a
// double free) is rejected with a diagnostic instead of corrupting the heap.
// Build with -DTERMMIK_LIBC_MALLOC to use libc instead (ASan/valgrind).
void *my_malloc(size_t size);
void *my_calloc(size_t nmemb, size_t size);
void *my_realloc(void *ptr, size_t size);
void my_free(void *ptr);
void my_print(const char *str);

#ifndef TERMMIK_LIBC_MALLOC
// Override standard libc calls
#define malloc my_malloc
#define calloc my_calloc
#define realloc my_realloc
#define free my_free
#endif

#endif
