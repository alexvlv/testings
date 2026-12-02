// gcc -Wall -Wextra -O2 drm-test.c -o drm-test $(pkg-config --cflags --libs libdrm)

#define _XOPEN_SOURCE 700

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <glob.h>

#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm.h>

#define CONNECTOR	"DP-1"
#define DEFAULT_MODE	"720p60"
#define DEFAULT_PATTERN	0

struct mode_def {
	const char *name;
	int width, height, clock;
	int hsync_start, hsync_end, htotal;
	int vsync_start, vsync_end, vtotal;
	uint32_t flags;
};

static const struct mode_def modes[] = {
	{ "1080p60", 1920, 1080, 148500, 2008, 2052, 2200, 1084, 1089, 1125, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
	{ "1080p50", 1920, 1080, 148500, 2448, 2492, 2640, 1084, 1089, 1125, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
	{ "1080p30", 1920, 1080,  74250, 2008, 2052, 2200, 1084, 1089, 1125, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
	{ "1080p25", 1920, 1080,  74250, 2448, 2492, 2640, 1084, 1089, 1125, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },

	{ "720p60", 1280, 720, 74250, 1390, 1430, 1650, 725, 730, 750, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
	{ "720p50", 1280, 720, 74250, 1720, 1760, 1980, 725, 730, 750, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
	{ "720p30", 1280, 720, 37125, 1390, 1430, 1650, 725, 730, 750, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },
	{ "720p25", 1280, 720, 37125, 1720, 1760, 1980, 725, 730, 750, DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC },

	{ "480p60", 720, 480, 27000, 736, 798, 858, 489, 495, 525, DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
	{ "480p50", 720, 480, 22500, 736, 798, 858, 489, 495, 525, DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
	{ "480p30", 720, 480, 13500, 736, 798, 858, 489, 495, 525, DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
	{ "480p25", 720, 480, 11250, 736, 798, 858, 489, 495, 525, DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC },
};

enum pattern_type {
	PATTERN_BARS,
	PATTERN_GRAY,
	PATTERN_CHECKER,
	PATTERN_GRID,
	PATTERN_GRADIENT
};

static const char *pattern_names[] = {
	"bars", "gray", "checker", "grid", "gradient"
};

static void print_version(void)
{
	fprintf(stderr, "Monitor mode tester [" __FILE__ "] built on "
		__DATE__ " " __TIME__ "\n");
}

static void print_help(const char *prog)
{
	print_version();

	printf("\nUsage: %s [-m mode] [-p pattern] [-h] [-v]\n\n", prog);
	printf("Options:\n");
	printf("  -m mode     Video mode (default: %s)\n", DEFAULT_MODE);
	printf("  -p pattern  Pattern name or index (default: %s)\n",
	       pattern_names[DEFAULT_PATTERN]);
	printf("  -h          Show version and help\n");
	printf("  -v          Show version\n\n");

	printf("Modes:\n");
	for (int i = 0; i < (int)(sizeof(modes) / sizeof(modes[0])); i++)
		printf("  %s\n", modes[i].name);

	printf("\nPatterns:\n");
	for (int i = 0; i < (int)(sizeof(pattern_names) /
				  sizeof(pattern_names[0])); i++)
		printf("  %d  %s\n", i, pattern_names[i]);
}

static const struct mode_def *find_mode(const char *name)
{
	for (int i = 0; i < (int)(sizeof(modes) / sizeof(modes[0])); i++)
		if (!strcmp(name, modes[i].name))
			return &modes[i];

	return NULL;
}

static int parse_pattern(const char *arg, enum pattern_type *pattern)
{
	char *end;
	long index;

	for (int i = 0; i < (int)(sizeof(pattern_names) /
				  sizeof(pattern_names[0])); i++) {
		if (!strcmp(arg, pattern_names[i])) {
			*pattern = i;
			return 0;
		}
	}

	index = strtol(arg, &end, 10);
	if (*arg && !*end && index >= 0 &&
	    index < (long)(sizeof(pattern_names) / sizeof(pattern_names[0]))) {
		*pattern = index;
		return 0;
	}

	return -1;
}

static int find_card(void)
{
	glob_t g;
	char *name;
	int card = -1;

	if (glob("/sys/class/drm/card*-" CONNECTOR, 0, NULL, &g))
		return -1;

	if (g.gl_pathc == 1) {
		name = strrchr(g.gl_pathv[0], '/') + 1;
		if (sscanf(name, "card%d-" CONNECTOR, &card) != 1)
			card = -1;
	}

	globfree(&g);
	return card;
}

static drmModeConnector *find_connector(int fd)
{
	drmModeRes *res;
	drmModeConnector *conn = NULL;

	res = drmModeGetResources(fd);
	if (!res)
		return NULL;

	for (int i = 0; i < res->count_connectors; i++) {
		conn = drmModeGetConnector(fd, res->connectors[i]);
		if (!conn)
			continue;

		if (conn->connection == DRM_MODE_CONNECTED &&
		    conn->connector_type == DRM_MODE_CONNECTOR_DisplayPort &&
		    conn->connector_type_id == 1)
			break;

		drmModeFreeConnector(conn);
		conn = NULL;
	}

	drmModeFreeResources(res);
	return conn;
}

static int find_crtc(int fd, drmModeRes *res,
		     drmModeConnector *conn, drmModeEncoder **enc_out)
{
	drmModeEncoder *enc;

	if (conn->encoder_id) {
		enc = drmModeGetEncoder(fd, conn->encoder_id);
		if (enc && enc->crtc_id) {
			*enc_out = enc;
			return enc->crtc_id;
		}
		if (enc)
			drmModeFreeEncoder(enc);
	}

	for (int i = 0; i < conn->count_encoders; i++) {
		enc = drmModeGetEncoder(fd, conn->encoders[i]);
		if (!enc)
			continue;

		for (int j = 0; j < res->count_crtcs; j++) {
			if (enc->possible_crtcs & (1 << j)) {
				*enc_out = enc;
				return res->crtcs[j];
			}
		}

		drmModeFreeEncoder(enc);
	}

	return 0;
}

static void fill_pattern(uint32_t *buf, unsigned pitch,
			 int width, int height, enum pattern_type pattern)
{
	static const uint32_t bars[] = {
		0x00ffffff, 0x00ffff00, 0x0000ffff, 0x0000ff00,
		0x00ff00ff, 0x00ff0000, 0x000000ff, 0x00000000
	};

	for (int y = 0; y < height; y++) {
		uint32_t *line = (uint32_t *)((char *)buf + y * pitch);

		for (int x = 0; x < width; x++) {
			unsigned v;
			uint32_t c;

			switch (pattern) {
			case PATTERN_BARS:
				c = bars[x * 8 / width];
				break;

			case PATTERN_GRAY:
				v = x * 255 / (width - 1);
				c = (v << 16) | (v << 8) | v;
				break;

			case PATTERN_CHECKER:
				c = ((x / 32) ^ (y / 32)) & 1 ?
					0x00ffffff : 0x00000000;
				break;

			case PATTERN_GRID:
				c = 0x00101010;
				if (x % 64 == 0 || y % 64 == 0 ||
				    x == width / 2 || y == height / 2 ||
				    x == 0 || y == 0 ||
				    x == width - 1 || y == height - 1)
					c = 0x00ffffff;
				break;

			case PATTERN_GRADIENT:
				c = ((x * 255 / (width - 1)) << 16) |
				    ((y * 255 / (height - 1)) << 8) |
				    ((x + y) * 255 / (width + height - 2));
				break;

			default:
				c = 0;
				break;
			}

			line[x] = c;
		}
	}
}

int main(int argc, char **argv)
{
	int fd = -1, card, crtc, ret = 1;
	int master = 0, crtc_set = 0;
	int width, height, old_connector_count = 0;
	unsigned int handle = 0, pitch = 0;
	uint64_t size = 0;
	uint32_t fb = 0;
	void *map = MAP_FAILED;
	drmModeRes *res = NULL;
	drmModeConnector *conn = NULL;
	drmModeEncoder *enc = NULL;
	drmModeCrtc *old = NULL;
	uint32_t *old_connectors = NULL;
	struct drm_mode_create_dumb create = { 0 };
	struct drm_mode_map_dumb map_dumb = { 0 };
	struct drm_mode_destroy_dumb destroy = { 0 };
	drmModeModeInfo mode = { 0 };
	const struct mode_def *def = find_mode(DEFAULT_MODE);
	enum pattern_type pattern = DEFAULT_PATTERN;
	const char *mode_name = DEFAULT_MODE;
	uint32_t conn_id;
	int opt;

	while ((opt = getopt(argc, argv, "m:p:hv")) != -1) {
		switch (opt) {
		case 'm':
			mode_name = optarg;
			break;
		case 'p':
			if (parse_pattern(optarg, &pattern)) {
				fprintf(stderr, "Unknown pattern: %s\n", optarg);
				return 1;
			}
			break;
		case 'h':
			print_help(argv[0]);
			return 0;
		case 'v':
			print_version();
			return 0;
		default:
			fprintf(stderr, "Use -h for help.\n");
			return 1;
		}
	}

	if (optind != argc) {
		fprintf(stderr, "Unexpected argument: %s\n", argv[optind]);
		fprintf(stderr, "Use -h for help.\n");
		return 1;
	}

	def = find_mode(mode_name);
	if (!def) {
		fprintf(stderr, "Unsupported mode: %s\n", mode_name);
		return 1;
	}

	width = def->width;
	height = def->height;

	mode.hdisplay = width;
	mode.hsync_start = def->hsync_start;
	mode.hsync_end = def->hsync_end;
	mode.htotal = def->htotal;
	mode.vdisplay = height;
	mode.vsync_start = def->vsync_start;
	mode.vsync_end = def->vsync_end;
	mode.vtotal = def->vtotal;
	mode.clock = def->clock;
	mode.vrefresh = atoi(def->name + strlen(def->name) - 2);
	mode.flags = def->flags;
	mode.type = DRM_MODE_TYPE_USERDEF;
	snprintf(mode.name, sizeof(mode.name), "%s", def->name);

	card = find_card();
	if (card < 0) {
		fprintf(stderr, "Cannot find DRM card for %s\n", CONNECTOR);
		goto out;
	}

	{
		char dev[64];

		snprintf(dev, sizeof(dev), "/dev/dri/card%d", card);
		fd = open(dev, O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			perror(dev);
			goto out;
		}
	}

	if (!drmIsMaster(fd)) {
		if (drmSetMaster(fd)) {
			perror("drmSetMaster");
			fprintf(stderr, "Run from a text console or stop the display manager.\n");
			goto out;
		}
		master = 1;
	}

	conn = find_connector(fd);
	if (!conn) {
		fprintf(stderr, "Connected DisplayPort connector not found\n");
		goto out;
	}
	conn_id = conn->connector_id;

	res = drmModeGetResources(fd);
	if (!res) {
		perror("drmModeGetResources");
		goto out;
	}

	crtc = find_crtc(fd, res, conn, &enc);
	if (!crtc) {
		fprintf(stderr, "No compatible CRTC found\n");
		goto out;
	}

	old = drmModeGetCrtc(fd, crtc);
	if (!old) {
		perror("drmModeGetCrtc");
		goto out;
	}

	old_connectors = calloc(res->count_connectors + 1,
				sizeof(*old_connectors));
	if (!old_connectors)
		goto out;

	for (int i = 0; i < res->count_connectors; i++) {
		drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
		drmModeEncoder *e;

		if (!c)
			continue;

		e = c->encoder_id ? drmModeGetEncoder(fd, c->encoder_id) : NULL;
		if (e && e->crtc_id == crtc)
			old_connectors[old_connector_count++] = c->connector_id;

		if (e)
			drmModeFreeEncoder(e);
		drmModeFreeConnector(c);
	}

	if (!old_connector_count)
		old_connectors[old_connector_count++] = conn_id;

	create.width = width;
	create.height = height;
	create.bpp = 32;

	if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create)) {
		perror("CREATE_DUMB");
		goto out;
	}

	handle = create.handle;
	pitch = create.pitch;
	size = create.size;

	map_dumb.handle = handle;
	if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map_dumb)) {
		perror("MAP_DUMB");
		goto out;
	}

	map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED,
		   fd, map_dumb.offset);
	if (map == MAP_FAILED) {
		perror("mmap");
		goto out;
	}

	fill_pattern(map, pitch, width, height, pattern);

	if (drmModeAddFB(fd, width, height, 24, 32, pitch, handle, &fb)) {
		perror("drmModeAddFB");
		goto out;
	}

	printf("Testing %s (%s) on /dev/dri/card%d (%s)\n",
	       mode.name, pattern_names[pattern], card, CONNECTOR);

	if (drmModeSetCrtc(fd, crtc, fb, 0, 0, &conn_id, 1, &mode)) {
		perror("drmModeSetCrtc");
		goto out;
	}

	crtc_set = 1;
	printf("Mode set. Check the monitor; press Enter to restore.\n");
	getchar();

	ret = 0;

out:
	if (crtc_set) {
		if (old->mode_valid) {
			if (drmModeSetCrtc(fd, crtc, old->buffer_id,
					   old->x, old->y,
					   old_connectors, old_connector_count,
					   &old->mode))
				perror("restore CRTC");
		} else if (drmModeSetCrtc(fd, crtc, 0, 0, 0, NULL, 0, NULL)) {
			perror("disable CRTC");
		}
	}

	if (fb)
		drmModeRmFB(fd, fb);

	if (map != MAP_FAILED)
		munmap(map, size);

	if (handle) {
		destroy.handle = handle;
		drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
	}

	free(old_connectors);
	if (old)
		drmModeFreeCrtc(old);
	if (enc)
		drmModeFreeEncoder(enc);
	if (res)
		drmModeFreeResources(res);
	if (conn)
		drmModeFreeConnector(conn);

	if (fd >= 0) {
		if (master)
			drmDropMaster(fd);
		close(fd);
	}

	return ret;
}
