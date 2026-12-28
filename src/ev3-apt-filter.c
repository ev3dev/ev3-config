// SPDX-License-Identifier: MIT
// Removes packages that are of little use on an EV3 from apt's package lists.
// apt needs more memory than the EV3 has for the full lists of Debian.
//
// usage: ev3-apt-filter HIDDEN-FILE STATUS-FILE LIST...
//
// HIDDEN-FILE has the names of the packages to remove, one on each line.
// Packages that are in dpkg's STATUS-FILE and packages with unknown names stay.

#define _GNU_SOURCE
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct file {
	const char *data;
	size_t size;
	struct stat st;
};

static uint32_t *hidden; // sorted hashes of the names
static size_t hidden_count;
static unsigned char *installed; // one flag for each entry of hidden

static int map(const char *path, struct file *f)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;

	if (fstat(fd, &f->st) < 0)
		err(1, "%s", path);

	f->size = f->st.st_size;
	f->data = "";
	if (f->size) {
		f->data = mmap(NULL, f->size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (f->data == MAP_FAILED)
			err(1, "%s", path);

		madvise((void *)f->data, f->size, MADV_SEQUENTIAL);
	}

	close(fd);
	return 0;
}

static int compare(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return (x > y) - (x < y);
}

// Returns the FNV-1a hash of the rest of the line at p.
static uint32_t hash_line(const char *p, const char *end)
{
	uint32_t hash = 2166136261u;

	for (; p < end && *p != '\n'; p++)
		hash = (hash ^ (unsigned char)*p) * 16777619u;

	return hash;
}

static void read_hidden(const char *path)
{
	struct file f;
	size_t lines = 1;

	if (map(path, &f) < 0)
		err(1, "%s", path);

	const char *end = f.data + f.size;

	for (const char *p = f.data; p < end; p++)
		lines += *p == '\n';

	hidden = calloc(lines, sizeof(*hidden));
	installed = calloc(lines, 1);

	if (!hidden || !installed)
		err(1, "calloc");

	for (const char *p = f.data, *q; p < end; p = q + 1) {
		q = memchr(p, '\n', end - p);
		if (!q)
			q = end;

		if (q > p)
			hidden[hidden_count++] = hash_line(p, q);
	}

	qsort(hidden, hidden_count, sizeof(*hidden), compare);

	if (f.size)
		munmap((void *)f.data, f.size);
}

// Returns the index in hidden of the package that starts at p, or -1.
static ssize_t find(const char *p, const char *end)
{
	static const char field[] = "Package: ";

	if ((size_t)(end - p) < sizeof(field) - 1 || memcmp(p, field, sizeof(field) - 1))
		return -1;

	uint32_t hash = hash_line(p + sizeof(field) - 1, end);
	uint32_t *found = bsearch(&hash, hidden, hidden_count, sizeof(*hidden), compare);

	return found ? found - hidden : -1;
}

// Returns the start of the entry after the one at p.
static const char *next(const char *p, const char *end)
{
	const char *q = memmem(p, end - p, "\n\n", 2);

	return q ? q + 2 : end;
}

static int write_all(int fd, const char *p, size_t size)
{
	while (size) {
		ssize_t n = write(fd, p, size);
		if (n < 0)
			return -1;

		p += n;
		size -= n;
	}

	return 0;
}

static int filter(const char *path)
{
	// apt asks the server for a list that is newer than the local one. With the
	// original time, it could take the shortened list for the complete one.
	static const struct timespec times[2];
	struct file f;
	char *tmp;
	int fd = -1, ret = -1;

	if (map(path, &f) < 0) {
		// Without any lists, the shell passes on the * as it is.
		if (errno == ENOENT)
			return 0;
		warn("%s", path);
		return -1;
	}

	// Not in partial/, because that belongs to the unprivileged user _apt.
	if (asprintf(&tmp, "%s.filter", path) < 0)
		err(1, "asprintf");

	const char *end = f.data + f.size, *keep = f.data;

	for (const char *p = f.data, *q; p < end; p = q) {
		q = next(p, end);

		ssize_t i = find(p, end);
		if (i < 0 || installed[i])
			continue;

		if (fd < 0) {
			unlink(tmp); // left over from an interrupted run
			fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
			if (fd < 0)
				goto out;
		}

		if (write_all(fd, keep, p - keep) < 0)
			goto out;

		keep = q;
	}

	if (fd >= 0 && (write_all(fd, keep, end - keep) < 0 || fchmod(fd, 0644) < 0 ||
			futimens(fd, times) < 0 || rename(tmp, path) < 0))
		goto out;

	ret = 0;

out:
	if (ret < 0) {
		warn("%s", tmp);
		if (fd >= 0)
			unlink(tmp);
	}

	if (fd >= 0)
		close(fd);

	free(tmp);

	if (f.size)
		munmap((void *)f.data, f.size);

	return ret;
}

int main(int argc, char **argv)
{
	struct file f;

	if (argc < 3)
		errx(1, "usage: %s HIDDEN-FILE STATUS-FILE LIST...", argv[0]);

	read_hidden(argv[1]);

	if (map(argv[2], &f) < 0)
		err(1, "%s", argv[2]);

	for (const char *p = f.data, *end = p + f.size; p < end; p = next(p, end)) {
		ssize_t i = find(p, end);
		if (i >= 0)
			installed[i] = 1;
	}

	if (f.size)
		munmap((void *)f.data, f.size);

	int ret = 0;
	for (int i = 3; i < argc; i++)
		if (filter(argv[i]) < 0)
			ret = 1;

	return ret;
}
