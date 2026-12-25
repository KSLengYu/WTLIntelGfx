/* Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT */
/*
 * xegfx-extdp: userspace control CLI for XeGfx Display 14 external DP.
 *
 * Usage:
 *   xegfx-extdp [--dry-run] probe
 *   xegfx-extdp [--dry-run] status
 *   xegfx-extdp [--dry-run] bars [--port N] [--mode IDX]
 *   xegfx-extdp [--dry-run] enable [--port N] [--mode IDX]
 *   xegfx-extdp [--dry-run] disable
 *   xegfx-extdp [--dry-run] retrain [--port N] [--mode IDX]
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

static int g_dry_run = 0;

static int read_str(const char *name, char *buf, size_t len)
{
	size_t n = len - 1;
	buf[0] = 0;
	if (sysctlbyname(name, buf, &n, NULL, 0) != 0)
		return -errno;
	buf[n] = 0;
	return 0;
}

static int read_i64(const char *name, long long *out)
{
	int v32 = 0;
	size_t n = sizeof(*out);
	if (sysctlbyname(name, out, &n, NULL, 0) == 0 && n == sizeof(*out))
		return 0;
	n = sizeof(v32);
	if (sysctlbyname(name, &v32, &n, NULL, 0) == 0) {
		*out = v32;
		return 0;
	}
	return -errno;
}

static int write_ctrl(const char *cmd)
{
	if (g_dry_run) {
		printf("[dry-run] sysctl -w debug.xegfx_extdp_ctrl=\"%s\"\n", cmd);
		return 0;
	}
	if (sysctlbyname("debug.xegfx_extdp_ctrl", NULL, NULL, (void *)cmd, strlen(cmd)) != 0) {
		fprintf(stderr, "error: debug.xegfx_extdp_ctrl=\"%s\" failed: %s\n", cmd, strerror(errno));
		return 1;
	}
	return 0;
}

static void print_status(void)
{
	char buf[16384];
	long long v = 0;

	if (g_dry_run) {
		printf("[dry-run] read debug.xegfx_extdp_mode, debug.xegfx_extdp_status, debug.xegfx_extfb_status, debug.xegfx_agdc_fbmap, debug.xegfx_agdc_maxfb, debug.nvaccel_xeflip_flips, debug.nvaccel_xeflip_ext_flips\n");
		return;
	}
	if (read_i64("debug.xegfx_extdp_mode", &v) == 0)
		printf("boot_mode=%lld\n", v);
	if (read_str("debug.xegfx_extdp_status", buf, sizeof(buf)) == 0)
		printf("%s", buf);
	else
		fprintf(stderr, "debug.xegfx_extdp_status unavailable (is XeGfx.kext loaded?)\n");
	if (read_str("debug.xegfx_extfb_status", buf, sizeof(buf)) == 0)
		printf("extfb: %s\n", buf);
	if (read_str("debug.xegfx_agdc_fbmap", buf, sizeof(buf)) == 0)
		printf("agdc_fbmap: %s\n", buf);
	if (read_i64("debug.xegfx_agdc_maxfb", &v) == 0)
		printf("agdc_maxfb: %lld\n", v);
	if (read_i64("debug.nvaccel_xeflip_flips", &v) == 0)
		printf("xeflip_pipeA: %lld\n", v);
	if (read_i64("debug.nvaccel_xeflip_ext_flips", &v) == 0)
		printf("xeflip_ext: %lld\n", v);
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s [--dry-run] <probe|status|bars|enable|disable|retrain> [--port 0..3] [--mode IDX]\n",
		prog);
}

int main(int argc, char **argv)
{
	const char *cmd = NULL;
	int port = -1, mode = -1;
	int i;
	char ctrl[128];

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dry-run") == 0) {
			g_dry_run = 1;
		} else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
			port = atoi(argv[++i]);
			if (port < 0 || port > 3) {
				fprintf(stderr, "error: --port must be 0..3\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
			mode = atoi(argv[++i]);
			if (mode < 0 || mode > 17) {
				fprintf(stderr, "error: --mode must be 0..17\n");
				return 2;
			}
		} else if (!cmd) {
			cmd = argv[i];
		} else {
			usage(argv[0]);
			return 2;
		}
	}
	if (!cmd) {
		usage(argv[0]);
		return 2;
	}
	if (strcmp(cmd, "status") == 0) {
		print_status();
		return 0;
	}
	if (strcmp(cmd, "probe") == 0) {
		if (write_ctrl("probe") != 0)
			return 1;
		print_status();
		return 0;
	}
	if (strcmp(cmd, "disable") == 0)
		return write_ctrl("disable");
	if (strcmp(cmd, "bars") == 0 || strcmp(cmd, "enable") == 0 || strcmp(cmd, "retrain") == 0) {
		int off = snprintf(ctrl, sizeof(ctrl), "%s", cmd);
		if (port >= 0)
			off += snprintf(ctrl + off, sizeof(ctrl) - (size_t)off, " port=%d", port);
		if (mode >= 0)
			off += snprintf(ctrl + off, sizeof(ctrl) - (size_t)off, " mode=%d", mode);
		if (write_ctrl(ctrl) != 0)
			return 1;
		if (!g_dry_run)
			print_status();
		return 0;
	}
	usage(argv[0]);
	return 2;
}
