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
#define WIDTH		1920
#define HEIGHT		1080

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
	int i;

	res = drmModeGetResources(fd);
	if (!res)
		return NULL;

	for (i = 0; i < res->count_connectors; i++) {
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
	int i, j;

	/* Prefer the currently active encoder. */
	if (conn->encoder_id) {
		enc = drmModeGetEncoder(fd, conn->encoder_id);
		if (enc && enc->crtc_id) {
			*enc_out = enc;
			return enc->crtc_id;
		}
		if (enc)
			drmModeFreeEncoder(enc);
	}

	/* Otherwise, find any compatible CRTC. */
	for (i = 0; i < conn->count_encoders; i++) {
		enc = drmModeGetEncoder(fd, conn->encoders[i]);
		if (!enc)
			continue;

		for (j = 0; j < res->count_crtcs; j++) {
			if (enc->possible_crtcs & (1 << j)) {
				*enc_out = enc;
				return res->crtcs[j];
			}
		}

		drmModeFreeEncoder(enc);
	}

	return 0;
}

static void fill_bars(uint32_t *buf, unsigned pitch)
{
	static const uint32_t colors[] = {
		0x00ffffff, 0x00ffff00, 0x0000ffff, 0x0000ff00,
		0x00ff00ff, 0x00ff0000, 0x000000ff, 0x00000000
	};
	int x, y;

	for (y = 0; y < HEIGHT; y++) {
		uint32_t *line = (uint32_t *)((char *)buf + y * pitch);

		for (x = 0; x < WIDTH; x++)
			line[x] = colors[x * 8 / WIDTH];
	}
}

int main(int argc, char **argv)
{
	int fd = -1, card, crtc, ret = 1;
	int master = 0, crtc_set = 0;
	int width, height;
	unsigned int handle = 0, pitch = 0;
	uint64_t size = 0;
	uint32_t fb = 0;
	void *map = MAP_FAILED;
	drmModeRes *res = NULL;
	drmModeConnector *conn = NULL;
	drmModeEncoder *enc = NULL;
	drmModeCrtc *old = NULL;
	uint32_t *old_connectors = NULL;
	int old_connector_count = 0;
	struct drm_mode_create_dumb create = { 0 };
	struct drm_mode_map_dumb map_dumb = { 0 };
	struct drm_mode_destroy_dumb destroy = { 0 };
	drmModeModeInfo mode = { 0 };
	uint32_t conn_id;

	if (argc != 2 || (strcmp(argv[1], "25") && strcmp(argv[1], "30"))) {
		fprintf(stderr, "Usage: %s 25|30\n", argv[0]);
		return 1;
	}

	width = WIDTH;
	height = HEIGHT;

	/* CTA-861 1080p25 / 1080p30 timings. */
	mode.hdisplay = width;
	mode.hsync_start = width + (atoi(argv[1]) == 25 ? 528 : 88);
	mode.hsync_end = mode.hsync_start + 44;
	mode.htotal = mode.hsync_end + (atoi(argv[1]) == 25 ? 148 : 148);
	mode.vdisplay = height;
	mode.vsync_start = height + 4;
	mode.vsync_end = mode.vsync_start + 5;
	mode.vtotal = 1125;
	mode.clock = 74250;
	mode.vrefresh = atoi(argv[1]);
	mode.flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC;
	mode.type = DRM_MODE_TYPE_USERDEF;
	snprintf(mode.name, sizeof(mode.name), "1920x1080p%d", mode.vrefresh);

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

	/* Remember all connectors currently attached to this CRTC. */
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

	/* Allocate a dumb framebuffer. */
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

	fill_bars(map, pitch);

	if (drmModeAddFB(fd, width, height, 24, 32, pitch, handle, &fb)) {
		perror("drmModeAddFB");
		goto out;
	}

	printf("Testing %s on /dev/dri/card%d\n", mode.name, card);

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
		} else {
			if (drmModeSetCrtc(fd, crtc, 0, 0, 0, NULL, 0, NULL))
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
