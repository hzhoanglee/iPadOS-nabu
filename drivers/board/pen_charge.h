/*
 * Charging the pen at the side of nabu: when the transmitter (IDT P9418 as "reverse" charger) may be on, and when it has
 * to go off. No hardware here: the driver (buttons.c) gives the chip's registers, its two supplies and the time, a host
 * test (workbench/pen_charge_test.c) a model of them.
 *
 * The sequence, the registers and the faults are those of Xiaomi's idtp9418.c (MiCode, nabu-r-oss). Its limits are the
 * chip's own faults, no pen found within 10 s, and a full pen; the ones on the readings are added here, above what
 * Android was seen to have with this pen: 7.1 to 8.8 V, 138 to 231 mA, 36 to 40 degrees
 * (44 here after a minute, on a warm tablet).
 * After any stop but a dark screen, the pen has to be taken away before it is charged again.
 */
#ifndef HAKIOS_PEN_CHARGE_H
#define HAKIOS_PEN_CHARGE_H

enum {
	PEN_REG_INT_CLEAR = 0x28, PEN_REG_INT = 0x30, PEN_REG_SOC = 0x3a, PEN_REG_MODE = 0x4d, PEN_REG_IIN = 0x6e,
	PEN_REG_VOUT = 0x70, PEN_REG_EPT = 0x74, PEN_REG_TX_CMD = 0x76, PEN_REG_TX_DATA = 0x78, PEN_REG_TEMP = 0x7a,
	PEN_REG_FOD = 0x92,
};
enum { PEN_TX_EN = 1u << 0, PEN_TX_CLEAR = 1u << 1, PEN_TX_FOD = 1u << 5 };
enum { PEN_INT_EPT = 1u << 0, PEN_INT_START_PING = 1u << 1, PEN_INT_CONFIGURED = 1u << 4, PEN_INT_OTHER_TX = 1u << 6 };

#define PEN_EPT_NO_ANSWER       (1u << 8)       /* the pen went quiet: the chip looks for it again */
#define PEN_EPT_FAULTS          0xfc01u         /* power, heat, foreign object, low, high, current; told to stop */
#define PEN_FOD_MW              500
#define PEN_FIND_MS             10000
#define PEN_LOOK_MS             1000
#define PEN_NO_LEVEL_MS         30000
#define PEN_HOT                 48
#define PEN_IIN_MAX             400
#define PEN_VOUT_MAX            10000
#define PEN_BAD_MAX             2               /* readings over a limit in a row */
#define PEN_LOST_MAX            3               /* transfers that failed in a row */
#define PEN_LATE_MS             5000            /* nobody looked for so long: the limits were not kept */
#define PEN_FULL_LOOKS          60              /* 100% for this many looks */
#define PEN_NEARLY              99              /* seen to stay there for long: full enough after a while */
#define PEN_NEARLY_MS           (15 * 60 * 1000)

struct pen_charge_ops {
	bool (*read)(uint16_t reg, uint8_t *bytes, unsigned count);
	bool (*write)(uint16_t reg, const uint8_t *bytes, unsigned count);
	void (*power)(bool on);
	bool (*interrupt)(void);
	void (*sleep_ms)(unsigned ms);
};

enum pen_charge_state { PEN_OFF, PEN_LOOKING, PEN_CHARGING, PEN_STOPPED };

struct pen_charge {
	const struct pen_charge_ops *ops;
	uint64_t session_ms;                    /* the most for one stay of the pen; 0 no such limit */
	enum pen_charge_state state;
	const char *reason;                     /* of the last stop */
	uint64_t since, find_by, look_at, level_by, used_ms, stepped, late, nearly;    /* late: the longest between two steps */
	unsigned bad, lost, full;
	unsigned vout, iin, temp, soc, ept;     /* soc 0xff: not known */
};

static inline bool
pen_charge_on(const struct pen_charge *pen)
{
	return pen->state == PEN_LOOKING || pen->state == PEN_CHARGING;
}

static inline void
pen_charge_stop(struct pen_charge *pen, uint64_t now, enum pen_charge_state state, const char *reason)
{
	pen->ops->power(false);
	if (pen_charge_on(pen)) {
		pen->used_ms += now - pen->since;
	}
	pen->state = state;
	pen->reason = reason;
	pen->soc = 0xff;
}

static inline bool
pen_charge_command(struct pen_charge *pen, uint8_t command)
{
	return pen->ops->write(PEN_REG_TX_CMD, &command, 1);
}

static inline void
pen_charge_start(struct pen_charge *pen, uint64_t now)
{
	static const uint8_t fod[2] = { PEN_FOD_MW & 0xff, PEN_FOD_MW >> 8 };
	const struct pen_charge_ops *ops = pen->ops;
	uint8_t value = 0;
	bool there = false;

	pen->state = PEN_LOOKING;
	pen->reason = NULL;
	pen->since = pen->stepped = now;
	pen->late = pen->nearly = 0;
	pen->find_by = now + PEN_FIND_MS;
	pen->bad = pen->lost = pen->full = 0;
	pen->vout = pen->iin = pen->temp = pen->ept = 0;
	pen->soc = 0xff;
	ops->power(true);
	for (unsigned tries = 0; tries < 10 && !there; tries++) {
		ops->sleep_ms(10);
		there = ops->read(PEN_REG_MODE, &value, 1);
	}
	if (!there) {
		pen_charge_stop(pen, now, PEN_STOPPED, "the chip does not answer");
		return;
	}
	if (value & 1) {
		pen_charge_stop(pen, now, PEN_STOPPED, "the tablet itself is on a wireless charger");
		return;
	}
	if (!ops->write(PEN_REG_FOD, &fod[0], 1) || !ops->write(PEN_REG_FOD + 1, &fod[1], 1)) {
		pen_charge_stop(pen, now, PEN_STOPPED, "the foreign object limit was not taken");
		return;
	}
	for (unsigned tries = 0; tries < 3; tries++) {
		value = 0;
		if (pen_charge_command(pen, PEN_TX_EN | PEN_TX_FOD)) {
			ops->sleep_ms(50);
			if (ops->read(PEN_REG_TX_DATA, &value, 1) && (value & 1)) {
				return;
			}
		}
	}
	pen_charge_stop(pen, now, PEN_STOPPED, "the transmitter did not start");
}

static inline bool
pen_charge_readings(struct pen_charge *pen)
{
	uint8_t iin[2], vout[2], temp;

	if (!pen->ops->read(PEN_REG_VOUT, vout, 2) || !pen->ops->read(PEN_REG_IIN, iin, 2) ||
	    !pen->ops->read(PEN_REG_TEMP, &temp, 1)) {
		return false;
	}
	pen->vout = vout[0] | (unsigned)vout[1] << 8;
	pen->iin = iin[0] | (unsigned)iin[1] << 8;
	pen->temp = temp;
	return true;
}

static inline void
pen_charge_interrupt(struct pen_charge *pen, uint64_t now)
{
	const struct pen_charge_ops *ops = pen->ops;
	uint8_t bytes[4], ept[2];

	if (!ops->read(PEN_REG_INT, bytes, 4) || !ops->write(PEN_REG_INT_CLEAR, bytes, 4) ||
	    !pen_charge_command(pen, PEN_TX_FOD | PEN_TX_CLEAR)) {
		if (++pen->lost >= PEN_LOST_MAX) {
			pen_charge_stop(pen, now, PEN_STOPPED, "the chip stopped answering");
		}
		return;
	}
	pen->lost = 0;
	uint32_t what = bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
	if (what & PEN_INT_EPT) {
		if (!ops->read(PEN_REG_EPT, ept, 2)) {
			pen_charge_stop(pen, now, PEN_STOPPED, "a fault that could not be read");
			return;
		}
		pen->ept = ept[0] | (unsigned)ept[1] << 8;
		if (pen->ept & PEN_EPT_FAULTS) {
			(void)pen_charge_readings(pen);         /* for the log */
			pen_charge_stop(pen, now, PEN_STOPPED, "the chip reports a fault");
			return;
		}
		if ((pen->ept & PEN_EPT_NO_ANSWER) && pen->state == PEN_CHARGING) {
			pen->state = PEN_LOOKING;
			pen->find_by = now + PEN_FIND_MS;
		}
		return;
	}
	if (what & PEN_INT_OTHER_TX) {
		pen_charge_stop(pen, now, PEN_STOPPED, "another charger is at the tablet");
		return;
	}
	if (what & PEN_INT_CONFIGURED) {
		if (!pen_charge_command(pen, PEN_TX_EN)) {
			pen_charge_stop(pen, now, PEN_STOPPED, "the transmitter was not told to go on");
			return;
		}
		if (pen->state != PEN_CHARGING) {
			pen->level_by = now + PEN_NO_LEVEL_MS;
			pen->look_at = now + 50;
		}
		pen->state = PEN_CHARGING;
	}
}

static inline void
pen_charge_look(struct pen_charge *pen, uint64_t now)
{
	const struct pen_charge_ops *ops = pen->ops;
	uint8_t soc;

	pen->look_at = now + PEN_LOOK_MS;
	if (!pen_charge_readings(pen) || !ops->read(PEN_REG_SOC, &soc, 1)) {
		if (++pen->lost >= PEN_LOST_MAX) {
			pen_charge_stop(pen, now, PEN_STOPPED, "the chip stopped answering");
		}
		return;
	}
	pen->lost = 0;
	bool bad = pen->temp >= PEN_HOT || pen->iin > PEN_IIN_MAX || pen->vout > PEN_VOUT_MAX;
	pen->bad = bad ? pen->bad + 1 : 0;
	if (pen->bad >= PEN_BAD_MAX) {
		pen_charge_stop(pen, now, PEN_STOPPED, pen->temp >= PEN_HOT ? "too hot" :
		    pen->iin > PEN_IIN_MAX ? "too much current" : "too much voltage");
		return;
	}
	if (soc <= 100) {
		pen->soc = soc;
		pen->level_by = now + PEN_NO_LEVEL_MS;
	} else if (now >= pen->level_by) {
		pen_charge_stop(pen, now, PEN_STOPPED, "the pen does not say how full it is");
		return;
	}
	pen->full = soc == 100 ? pen->full + 1 : 0;
	if (soc < PEN_NEARLY) {
		pen->nearly = 0;
	} else if (soc <= 100 && pen->nearly == 0) {
		pen->nearly = now;
	}
	if (pen->full >= PEN_FULL_LOOKS || (pen->nearly != 0 && now - pen->nearly >= PEN_NEARLY_MS)) {
		pen_charge_stop(pen, now, PEN_STOPPED, "the pen is full");
	}
}

/* Once every 20 ms or so. `allowed' false: nobody can look after it now. */
static inline void
pen_charge_step(struct pen_charge *pen, bool attached, bool allowed, uint64_t now)
{
	if (!attached) {
		if (pen_charge_on(pen)) {
			pen_charge_stop(pen, now, PEN_OFF, "the pen was taken away");
		}
		pen->state = PEN_OFF;
		pen->used_ms = 0;
		return;
	}
	if (!pen_charge_on(pen)) {
		if (pen->state == PEN_OFF && allowed) {
			pen_charge_start(pen, now);
		}
		return;
	}
	if (now - pen->stepped > pen->late) {
		pen->late = now - pen->stepped;
	}
	pen->stepped = now;
	if (pen->late > PEN_LATE_MS) {
		pen_charge_stop(pen, now, PEN_STOPPED, "it was not looked after");
		return;
	}
	if (!allowed) {
		pen_charge_stop(pen, now, PEN_OFF, "the screen is dark");
		return;
	}
	if (pen->session_ms != 0 && pen->used_ms + (now - pen->since) >= pen->session_ms) {
		pen_charge_stop(pen, now, PEN_STOPPED, "the time allowed is over");
		return;
	}
	if (pen->ops->interrupt()) {
		pen_charge_interrupt(pen, now);
	}
	if (pen->state == PEN_LOOKING && now >= pen->find_by) {
		pen_charge_stop(pen, now, PEN_STOPPED, "no pen answered");
	}
	if (pen->state == PEN_CHARGING && now >= pen->look_at) {
		pen_charge_look(pen, now);
	}
}

#endif
