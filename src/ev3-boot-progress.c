// SPDX-License-Identifier: MIT
// Shows a progress bar while the EV3 starts.
//
// This program is /init in a small initramfs, which U-Boot loads together with the
// kernel. One process draws the bar. The other one mounts the SD card and then
// becomes /sbin/init. So the bar is there several seconds before systemd could
// start a service, and it can show what is wrong if the SD card does not work.
//
// ev3-shutdown-progress.service starts the same program when the EV3 shuts down.
//
// The bar follows the clock. It expects that this startup takes as long as the
// last one, which is stored in TIME_FILE.
//
// The end is when another program, normally brickman, switches to its own text
// console. The kernel asks this program first, so they never draw at the same
// time. If this takes too long, a page with a link for help replaces the bar.

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "boot-logo.xbm"
#include "font-6x10.h"
#include "help-qr.xbm"

#define TIME_FILE "/var/lib/ev3-boot-progress"
#define DEFAULT_MS 40000
#define MIN_MS 10000
#define MAX_MS 300000
#define ROOT_ERROR_MS 10000
#define SHUTDOWN_MS 14000

// position in the picture
#define BAR_X 19
#define BAR_Y 104
#define BAR_WIDTH 140
#define BAR_HEIGHT 10
#define BAR_BORDER 2
#define STEP_WIDTH 4
#define STEPS ((BAR_WIDTH - 2 * BAR_BORDER) / STEP_WIDTH)

// Both processes share these: errno of the last mount() and of a failed exec of init.
static int *root_error;
static int *init_error;
static const char *root;
static int fb;
static int tty;
static size_t pixel_size;
static size_t line_size;
static size_t screen_size;
static unsigned char *screen; // copy of the whole screen
static unsigned char *picture; // place of the picture in this copy

// time since the start of the kernel
static int now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int read_expected_time(void)
{
	char text[16] = "";
	int time, fd = open(TIME_FILE, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return DEFAULT_MS;

	if (read(fd, text, sizeof(text) - 1) < 0)
		text[0] = 0;

	close(fd);
	time = atoi(text);
	return time >= MIN_MS && time <= MAX_MS ? time : DEFAULT_MS;
}

static void write_expected_time(int time)
{
	int fd;

	if (time < MIN_MS || time > MAX_MS)
		return;

	fd = open(TIME_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;

	dprintf(fd, "%d\n", time);
	close(fd);
}

static void draw_box(int x, int y, int width, int height, int value)
{
	for (int i = 0; i < height; i++)
		memset(picture + (y + i) * line_size + x * pixel_size, value,
		       width * pixel_size);
}

static void draw_bitmap(int left, int top, const unsigned char *bits, int width,
			int height, int scale)
{
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++)
			if (bits[x / 8] >> (x % 8) & 1)
				draw_box(left + x * scale, top + y * scale, scale, scale, 0);

		bits += (width + 7) / 8;
	}
}

static void draw_char(int x, int y, char c, int value)
{
	const unsigned char *rows = font[(c >= ' ' && c <= '~' ? c : '?') - ' '];

	for (int row = 0; row < FONT_HEIGHT; row++)
		for (int i = 0; i < FONT_WIDTH; i++)
			if (rows[row] >> i & 1)
				draw_box(x + i, y + row, 1, 1, value);
}

// Draws text with the given number of characters in each line.
static void draw_text(int x, int y, int columns, int lines, const char *text)
{
	int column = 0;

	while (*text) {
		int word = strcspn(text, " ");

		// Start a new line if the word fits there, but not in this line.
		if (column && column + word > columns && word <= columns) {
			column = 0;
			lines--;
			y += FONT_HEIGHT;
		}

		// the word and the space after it
		for (int i = 0; i <= word && *text; i++, text++) {
			if (column == columns) {
				if (*text == ' ')
					continue;

				column = 0;
				lines--;
				y += FONT_HEIGHT;
			}

			if (lines <= 0)
				return;

			draw_char(x + column++ * FONT_WIDTH, y, *text, 0);
		}
	}
}

static bool show_screen(void)
{
	return pwrite(fb, screen, screen_size, 0) > 0;
}

static bool draw_logo(void)
{
	draw_box(0, 0, logo_width, logo_height, 0xff);
	draw_bitmap(0, 0, logo_bits, logo_width, logo_height, 1);
	draw_box(BAR_X, BAR_Y, BAR_WIDTH, BAR_HEIGHT, 0);
	draw_box(BAR_X + BAR_BORDER / 2, BAR_Y + BAR_BORDER / 2,
		 BAR_WIDTH - BAR_BORDER, BAR_HEIGHT - BAR_BORDER, 0xff);
	return show_screen();
}

static bool draw_problem(const char *problem, const char *details)
{
	const char *title = "Startup problem";

	draw_box(0, 0, logo_width, logo_height, 0xff);
	draw_box(0, 0, logo_width, FONT_HEIGHT + 4, 0);
	for (int i = 0; title[i]; i++)
		draw_char(44 + i * FONT_WIDTH, 2, title[i], 0xff);

	draw_text(4, 18, 28, 2, problem);
	draw_bitmap(4, 45, help_qr_bits, help_qr_width, help_qr_height, 3);
	draw_text(86, 45, 15, 2, "Help: ev3dev.org/help");
	draw_text(86, 70, 15, 5, details);
	return show_screen();
}

// Looks for a new error in the log of the kernel that explains why the startup hangs.
// Other errors are not helpful, because some of them are there in every startup.
static void read_kernel_error(int log, char *error, size_t size)
{
	static const char *const words[] = { "mmc", "EXT4-fs", "I/O error", "Out of memory" };
	char line[1024];
	ssize_t length;

	while ((length = read(log, line, sizeof(line) - 1)) > 0 || errno == EPIPE) {
		char *text;

		if (length <= 0)
			continue;

		line[length] = 0;
		text = strchr(line, ';');

		// The number at the beginning is the level. 0 to 3 are errors from the kernel.
		if (!text || atoi(line) > 3)
			continue;

		text[strcspn(text, "\n")] = 0;

		for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++)
			if (strstr(text, words[i]))
				snprintf(error, size, "%s", text + 1);
	}
}

static void show_problem(bool mounted, int log)
{
	static char last_text[256], kernel_error[80];
	const char *problem;
	char details[80], text[256];
	char disk[32];

	read_kernel_error(log, kernel_error, sizeof(kernel_error));
	snprintf(details, sizeof(details), "%s", kernel_error);

	if (*init_error) {
		problem = "Can't start systemd.";
		snprintf(details, sizeof(details), "%s", strerror(*init_error));
	} else if (mounted) {
		problem = "The startup is taking too long.";
	} else {
		snprintf(disk, sizeof(disk), "%s", root);
		if (!strncmp(disk, "/dev/mmcblk", 11))
			disk[strcspn(disk, "p")] = 0;

		if (access(disk, F_OK) < 0)
			problem = "Linux can't find the SD card.";
		else if (access(root, F_OK) < 0)
			problem = "Partition 2 is missing on the SD card.";
		else
			problem = "Can't open the files on the SD card.";

		if (!details[0])
			snprintf(details, sizeof(details), "%s: %s", root,
				 strerror(*root_error));
	}

	// Each update of the display takes time, so only do it if something is new.
	snprintf(text, sizeof(text), "%s%s", problem, details);
	if (strcmp(text, last_text)) {
		strcpy(last_text, text);
		draw_problem(problem, details);
	}
}

static bool draw_bar(int steps)
{
	unsigned char *start = picture + BAR_Y * line_size;

	int width = steps * STEP_WIDTH;

	draw_box(BAR_X + BAR_BORDER, BAR_Y + BAR_BORDER, width,
		 BAR_HEIGHT - 2 * BAR_BORDER, 0);
	draw_box(BAR_X + BAR_BORDER + width, BAR_Y + BAR_BORDER,
		 STEPS * STEP_WIDTH - width, BAR_HEIGHT - 2 * BAR_BORDER, 0xff);
	return pwrite(fb, start, BAR_HEIGHT * line_size, start - screen) > 0;
}

// The boot script uses fbcon=map:1, so that the kernel does not draw its messages
// before this program runs. This connects the text consoles to the display.
static void connect_consoles(void)
{
	struct fb_con2fbmap map = { .console = 1, .framebuffer = 0 };

	ioctl(fb, FBIOPUT_CON2FBMAP, &map);
}

static bool open_screen(void)
{
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;

	if (ioctl(fb, FBIOGET_VSCREENINFO, &var) < 0
	    || ioctl(fb, FBIOGET_FSCREENINFO, &fix) < 0)
		return false;

	if (var.bits_per_pixel < 8 || var.xres < logo_width || var.yres < logo_height)
		return false;

	pixel_size = var.bits_per_pixel / 8;
	line_size = fix.line_length;
	screen_size = var.yres * line_size;
	screen = malloc(screen_size);
	if (!screen)
		return false;

	picture = screen + (var.yres - logo_height) / 2 * line_size
		+ (var.xres - logo_width) / 2 * pixel_size;
	memset(screen, 0xff, screen_size);
	return draw_logo();
}

// Normally the text console turns the display on, but the kernel skips that with
// KD_GRAPHICS.
static bool turn_display_on(void)
{
	struct fb_var_screeninfo var;

	if (ioctl(fb, FBIOGET_VSCREENINFO, &var) < 0)
		return false;

	var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	return ioctl(fb, FBIOPUT_VSCREENINFO, &var) == 0;
}

// Up to 90% of the expected time, the bar has a constant speed. After that it gets
// slower and slower, so it never reaches the end.
static int bar_steps(int time, int expected)
{
	int knee = expected / 10 * 9, rest = expected - knee;
	long long part = time;

	if (time > knee)
		part = knee + (long long)rest * (time - knee) / (rest + time - knee);

	return part * STEPS / expected;
}

// With KD_GRAPHICS, the kernel does not draw text. It then also refuses to switch to
// other consoles, except with VT_PROCESS. If this program dies, the kernel undoes both
// when it wants to switch.
static bool claim_console(void)
{
	struct vt_mode mode = { .mode = VT_PROCESS, .relsig = SIGUSR1, .acqsig = SIGUSR1 };

	return ioctl(tty, VT_SETMODE, &mode) == 0;
}

static void show_progress(void)
{
	struct vt_mode normal_mode = { .mode = VT_AUTO };
	int console_mode, expected = DEFAULT_MS, time, sig, steps = 0, offset = 0;
	int log = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	bool mounted = false, problem = false;
	sigset_t signals;

	if (!claim_console())
		return;

	if (ioctl(tty, KDSETMODE, KD_GRAPHICS) < 0 || !open_screen()
	    || !turn_display_on()) {
		ioctl(tty, KDSETMODE, KD_TEXT);
		return;
	}

	connect_consoles();

	sigemptyset(&signals);
	sigaddset(&signals, SIGUSR1);
	sigaddset(&signals, SIGUSR2);
	sigaddset(&signals, SIGTERM);

	do {
		struct timespec wait = {
			.tv_sec = expected / STEPS / 1000,
			.tv_nsec = expected / STEPS % 1000 * 1000000,
		};
		int new_steps;

		// If brickman stops before it has its own console, the kernel hangs up all
		// open files of this one.
		if (ioctl(tty, KDGETMODE, &console_mode) < 0) {
			close(tty);
			tty = open("/dev/tty1", O_RDWR | O_NOCTTY | O_CLOEXEC);
			if (!claim_console() || ioctl(tty, KDGETMODE, &console_mode) < 0)
				return;
		}

		// Another program wants text on this console, such as a login prompt.
		if (console_mode != KD_GRAPHICS)
			return;

		time = now_ms() - offset;
		new_steps = bar_steps(time, expected);

		if (*init_error || time > (mounted ? 2 * expected : ROOT_ERROR_MS)) {
			problem = true;
			show_problem(mounted, log);
		} else if (new_steps > steps) {
			steps = new_steps;
			draw_bar(steps);
		}

		sig = sigtimedwait(&signals, NULL, &wait);

		// The SD card is mounted.
		if (sig == SIGUSR2) {
			mounted = true;
			sig = -1;

			if (chroot("/proc/1/root") == 0)
				expected = read_expected_time();

			// This took a long time, so start again.
			if (problem) {
				offset = now_ms();
				steps = 0;
				problem = false;
				draw_logo();
			}
		}
	} while (sig < 0);

	time = now_ms();
	if (sig == SIGUSR1) {
		// The bar can stay on the screen until the other program draws something.
		if (!problem)
			draw_bar(STEPS);
		ioctl(tty, VT_RELDISP, 1);
	}

	ioctl(tty, KDSETMODE, KD_TEXT);
	ioctl(tty, VT_SETMODE, &normal_mode);

	// Do not write to the SD card each time.
	if (sig == SIGUSR1 && !offset && abs(time - expected) > 2000) {
		// If brickman was started much later by hand, or someone switched to another
		// console earlier, that is not the usual time.
		if (time > 2 * expected)
			time = 2 * expected;
		else if (time < expected * 3 / 4)
			time = expected * 3 / 4;
		write_expected_time(time);
	}
}

static void ignore_signal(int signal)
{
	(void)signal;
}

// The bar gets shorter until the EV3 turns off or restarts. systemd does not kill this
// program, because its name starts with "@".
//
// This has its own console, because systemd and other programs use tty1.
static int show_shutdown(void)
{
	struct vt_mode normal_mode = { .mode = VT_AUTO };
	struct itimerval second = { .it_interval.tv_sec = 1, .it_value.tv_sec = 1 };
	int start = now_ms(), last_steps = STEPS, number, result;
	char name[16];

	fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	tty = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (ioctl(tty, VT_OPENQRY, &number) < 0 || number < 1)
		return 1;

	close(tty);
	snprintf(name, sizeof(name), "/dev/tty%d", number);
	tty = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);

	// This is still running when the SD card is not in use anymore.
	mlockall(MCL_CURRENT | MCL_FUTURE);

	// If the last program on this console was killed, the console still belongs to it.
	// Then the kernel would undo KD_GRAPHICS when it switches.
	ioctl(tty, VT_SETMODE, &normal_mode);

	// Set KD_GRAPHICS first, so that the kernel does not draw text in between. It
	// also keeps other programs from switching to another console.
	if (ioctl(tty, KDSETMODE, KD_GRAPHICS) < 0)
		return 1;

	// The program on the screen has to agree. If it hangs, ask again each second until
	// systemd has stopped it.
	sigaction(SIGALRM, &(struct sigaction){ .sa_handler = ignore_signal }, NULL);
	setitimer(ITIMER_REAL, &second, NULL);
	do {
		ioctl(tty, VT_ACTIVATE, number);
		result = ioctl(tty, VT_WAITACTIVE, number);
	} while (result < 0 && errno == EINTR);
	setitimer(ITIMER_REAL, &(struct itimerval){ 0 }, NULL);

	if (result < 0 || !open_screen()) {
		ioctl(tty, KDSETMODE, KD_TEXT);
		return 1;
	}

	draw_bar(STEPS);

	for (;;) {
		int steps = STEPS - bar_steps(now_ms() - start, SHUTDOWN_MS);

		if (steps < last_steps) {
			last_steps = steps;
			draw_bar(steps);
		}

		usleep(SHUTDOWN_MS * 1000 / STEPS);
	}
}

// Finds the last "NAME=..." in the options of the kernel.
static const char *kernel_option(const char *name, const char *default_value)
{
	static char options[4096];
	const char *value = default_value;
	char copy[sizeof(options)];
	int size, fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return default_value;

	size = read(fd, copy, sizeof(copy) - 1);
	close(fd);
	copy[size > 0 ? size : 0] = 0;

	for (char *word = strtok(copy, " \n"); word; word = strtok(NULL, " \n"))
		if (!strncmp(word, name, strlen(name)))
			value = strcpy(options, word + strlen(name));

	return value == default_value ? value : strdup(value);
}

// Waits until the SD card is there and makes it the root of the file system.
static void mount_root(void)
{
	const struct timespec wait = { .tv_nsec = 20000000 };
	mkdir("/root", 0700);

#ifdef TEST_CARD_DELAY_MS
	while (now_ms() < TEST_CARD_DELAY_MS)
		nanosleep(&wait, NULL);
#endif

	while (mount(root, "/root", "ext4", 0, NULL) < 0) {
		*root_error = errno;
		nanosleep(&wait, NULL);
	}

	mount("/dev", "/root/dev", NULL, MS_MOVE, NULL);
	chdir("/root");
	mount(".", "/", NULL, MS_MOVE, NULL);
	chroot(".");
	chdir("/");
}

int main(int argc, char **argv)
{
	const char *init;
	sigset_t signals;
	pid_t child;

	(void)argc;

	if (getpid() != 1)
		return show_shutdown();

	mkdir("/dev", 0755);
	mkdir("/proc", 0755);
	mount("devtmpfs", "/dev", "devtmpfs", 0, "mode=0755");
	mount("proc", "/proc", "proc", 0, NULL);
	init = kernel_option("init=", "/sbin/init");
	root = kernel_option("root=", "/dev/mmcblk0p2");
	root_error = mmap(NULL, 2 * sizeof(int), PROT_READ | PROT_WRITE,
			  MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	init_error = root_error + 1;

	// Do this before mount_root() moves /dev.
	fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	tty = open("/dev/tty1", O_RDWR | O_NOCTTY | O_CLOEXEC);

	sigemptyset(&signals);
	sigaddset(&signals, SIGUSR1);
	sigaddset(&signals, SIGUSR2);
	sigaddset(&signals, SIGTERM);
	sigprocmask(SIG_BLOCK, &signals, NULL);

	child = fork();
	if (child == 0) {
		show_progress();

		// in case show_progress() had an error before it did this
		connect_consoles();
		return 0;
	}

	if (child < 0)
		connect_consoles();

	sigprocmask(SIG_UNBLOCK, &signals, NULL);
	mount_root();

	if (child > 0)
		kill(child, SIGUSR2);

	argv[0] = (char *)init;
	execv(init, argv);
	*init_error = errno;
	perror(init);

	// The kernel stops if this process ends. Then the display could not show the error.
	for (;;)
		pause();
}
