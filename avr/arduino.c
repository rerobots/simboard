/*
Copyright (C) 2026 rerobots, Inc.
*/

#include <getopt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <simavr/sim_avr.h>
#include <simavr/sim_hex.h>
#include <simavr/sim_time.h>
#include <simavr/sim_cycle_timers.h>
#include <simavr/avr_ioport.h>
#include <simavr/avr_uart.h>


#define DEFAULT_MCU "atmega328p"
#define DEFAULT_FREQ 16000000
#define SAMPLE_PERIOD_USEC 100000
#define MAX_PORTS 16


typedef struct emulator_t {
	avr_t *avr;
	char port_names[MAX_PORTS];
	int num_ports;
	avr_cycle_count_t sample_period;
	avr_cycle_count_t last_printed;
	int printed_any;
	int realtime;
	int time_up;
	struct timespec start;
} emulator_t;


static int log_level = LOG_ERROR;

static void stderr_logger(avr_t *avr, const int level, const char *format, va_list ap)
{
	if (level <= log_level) {
		vfprintf(stderr, format, ap);
	}
}


static void no_sleep(avr_t *avr, avr_cycle_count_t howLong)
{
}


static void print_sample(emulator_t *emu)
{
	avr_t *avr = emu->avr;
	avr_ioport_state_t state;
	int i;

	printf("{\"t\": %.3f, \"ports\": {",
	       (double)avr_cycles_to_nsec(avr, avr->cycle) / 1e9);
	for (i = 0; i < emu->num_ports; i++) {
		avr_ioctl(avr, AVR_IOCTL_IOPORT_GETSTATE(emu->port_names[i]), &state);
		printf("%s\"%c\": {\"ddr\": %u, \"port\": %u, \"pin\": %u}",
		       (i > 0) ? ", " : "", emu->port_names[i],
		       (unsigned)state.ddr, (unsigned)state.port, (unsigned)state.pin);
	}
	printf("}}\n");
	fflush(stdout);

	emu->last_printed = avr->cycle;
	emu->printed_any = 1;
}


static void pace(emulator_t *emu)
{
	struct timespec now, delay;
	uint64_t sim_ns, wall_ns;

	sim_ns = avr_cycles_to_nsec(emu->avr, emu->avr->cycle);
	clock_gettime(CLOCK_MONOTONIC, &now);
	wall_ns = (uint64_t)(now.tv_sec - emu->start.tv_sec) * 1000000000ULL
		+ now.tv_nsec - emu->start.tv_nsec;
	if (sim_ns > wall_ns) {
		delay.tv_sec = (sim_ns - wall_ns) / 1000000000ULL;
		delay.tv_nsec = (sim_ns - wall_ns) % 1000000000ULL;
		nanosleep(&delay, NULL);
	}
}


static avr_cycle_count_t time_limit_timer(avr_t *avr, avr_cycle_count_t when, void *param)
{
	emulator_t *emu = (emulator_t *)param;
	if (emu->realtime) {
		pace(emu);
	}
	emu->time_up = 1;
	return 0;
}


static avr_cycle_count_t sample_timer(avr_t *avr, avr_cycle_count_t when, void *param)
{
	emulator_t *emu = (emulator_t *)param;
	if (emu->realtime) {
		pace(emu);
	}
	print_sample(emu);
	return when + emu->sample_period;
}


static int is_halted(avr_t *avr)
{
	uint16_t opcode;
	if (avr->sreg[S_I] || avr->pc + 1 > avr->flashend) {
		return 0;
	}
	opcode = avr->flash[avr->pc] | (avr->flash[avr->pc + 1] << 8);
	return opcode == 0xCFFF;
}


static int load_firmware(avr_t *avr, const char *path)
{
	ihex_chunk_p chunks = NULL;
	int num_chunks, i;
	int loaded = 0;

	num_chunks = read_ihex_chunks(path, &chunks);
	if (num_chunks <= 0) {
		fprintf(stderr, "error: failed to read Intel HEX file: %s\n", path);
		return -1;
	}
	for (i = 0; i < num_chunks; i++) {
		if ((uint64_t)chunks[i].baseaddr + chunks[i].size > (uint64_t)avr->flashend + 1) {
			fprintf(stderr, "warning: ignoring HEX chunk at 0x%x (%u bytes) outside of flash\n",
			        chunks[i].baseaddr, chunks[i].size);
			continue;
		}
		memcpy(avr->flash + chunks[i].baseaddr, chunks[i].data, chunks[i].size);
		loaded++;
	}
	free_ihex_chunks(chunks);
	if (loaded == 0) {
		fprintf(stderr, "error: no program found in %s\n", path);
		return -1;
	}
	avr->pc = 0;
	avr->codeend = avr->flashend;
	return 0;
}


static void usage(const char *prog)
{
	fprintf(stderr,
            "Usage: %s [-m MCU] [-f FREQ] [-t SECONDS] [-x] [-v] FILE.hex\n"
            "\n"
            "Run firmware in simavr until it finishes, printing the state of\n"
            "each I/O port as one JSON object per line, 10 times per second.\n"
            "\n"
            "  -m MCU      microcontroller (default: " DEFAULT_MCU ")\n"
            "  -f FREQ     clock frequency in Hz (default: %d)\n"
            "  -t SECONDS  stop after this much simulated time (default: no limit)\n"
            "  -x          run as fast as possible instead of in real time\n"
            "  -v          verbose simavr logging on stderr (repeat for more)\n"
            "  -h          show this help\n",
            prog,
            DEFAULT_FREQ
        );
}


int main(int argc, char **argv)
{
	emulator_t emu;
	const char *mcu = DEFAULT_MCU;
	long freq = DEFAULT_FREQ;
	const char *hex_path;
	avr_ioport_state_t port_state;
	uint32_t flags;
	char name, uart;
	char *end;
	double time_limit = 0;
	avr_cycle_count_t limit_cycles;
	int opt, state;

	memset(&emu, 0, sizeof(emu));
	emu.realtime = 1;

	while ((opt = getopt(argc, argv, "m:f:t:xvh")) != -1) {
		switch (opt) {
			case 'm':
				mcu = optarg;
				break;
			case 'f':
				freq = strtol(optarg, NULL, 10);
				if (freq < 1) {
					fprintf(stderr, "error: frequency must be greater than 0\n");
					return 1;
				}
				break;
			case 't':
				time_limit = strtod(optarg, &end);
				if (end == optarg || *end != '\0' || !(time_limit > 0)) {
					fprintf(stderr, "error: time limit must be a number of seconds greater than 0\n");
					return 1;
				}
				break;
			case 'x':
				emu.realtime = 0;
				break;
			case 'v':
				log_level++;
				break;
			case 'h':
				usage(argv[0]);
				return 0;
			default:
				usage(argv[0]);
				return 1;
		}
	}
	if (optind != argc - 1) {
		usage(argv[0]);
		return 1;
	}
	hex_path = argv[optind];

	avr_global_logger_set(stderr_logger);

	emu.avr = avr_make_mcu_by_name(mcu);
	if (!emu.avr) {
		fprintf(stderr, "error: unknown MCU: %s\n", mcu);
		return 1;
	}
	avr_init(emu.avr);
	emu.avr->frequency = freq;
	emu.avr->log = log_level;
	emu.avr->sleep = no_sleep;

	if (load_firmware(emu.avr, hex_path)) {
		return 1;
	}

	for (uart = '0'; uart <= '3'; uart++) {
		flags = 0;
		if (avr_ioctl(emu.avr, AVR_IOCTL_UART_GET_FLAGS(uart), &flags) == 0) {
			flags &= ~AVR_UART_FLAG_STDIO;
			avr_ioctl(emu.avr, AVR_IOCTL_UART_SET_FLAGS(uart), &flags);
		}
	}

	for (name = 'A'; name <= 'L' && emu.num_ports < MAX_PORTS; name++) {
		if (avr_ioctl(emu.avr, AVR_IOCTL_IOPORT_GETSTATE(name), &port_state) == 0) {
			emu.port_names[emu.num_ports++] = name;
		}
	}

	emu.sample_period = avr_usec_to_cycles(emu.avr, SAMPLE_PERIOD_USEC);
	avr_cycle_timer_register(emu.avr, emu.sample_period, sample_timer, &emu);
	if (time_limit > 0) {
		limit_cycles = (avr_cycle_count_t)(time_limit * freq + 0.5);
		if (limit_cycles < 1) {
			limit_cycles = 1;
		}
		avr_cycle_timer_register(emu.avr, limit_cycles, time_limit_timer, &emu);
	}

	clock_gettime(CLOCK_MONOTONIC, &emu.start);
	do {
		state = avr_run(emu.avr);
		if (is_halted(emu.avr)) {
			state = cpu_Done;
		}
	} while (state != cpu_Done && state != cpu_Crashed && !emu.time_up);

	if (!emu.printed_any || emu.last_printed != emu.avr->cycle) {
		print_sample(&emu);
	}

	avr_terminate(emu.avr);

	if (state == cpu_Crashed) {
		fprintf(stderr, "error: firmware crashed\n");
		return 2;
	}
	return 0;
}
