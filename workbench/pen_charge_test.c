/* Host test of drivers/board/pen_charge.h with a model of the chip: that every way out switches the supply off. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../drivers/board/pen_charge.h"

static uint8_t reg[256];
static bool on, dead, quiet, deaf;      /* deaf: does not start; quiet: no pen answers */
static uint32_t pending;
static uint64_t now, powered;
static unsigned starts, stage;

static bool m_read(uint16_t r, uint8_t *b, unsigned n)
{
	if (!on || dead) return false;
	for (unsigned i = 0; i < n; i++) reg[PEN_REG_INT + i] = (uint8_t)(pending >> (8 * i));
	memcpy(b, reg + r, n);
	return true;
}
static bool m_write(uint16_t r, const uint8_t *b, unsigned n)
{
	if (!on || dead) return false;
	memcpy(reg + r, b, n);
	if (r == PEN_REG_TX_CMD) {
		if (*b & PEN_TX_CLEAR) pending &= ~(reg[0x28] | (uint32_t)reg[0x29] << 8 | (uint32_t)reg[0x2a] << 16 | (uint32_t)reg[0x2b] << 24);
		if (*b & PEN_TX_EN) reg[PEN_REG_TX_DATA] = !deaf;
	}
	return true;
}
static void m_power(bool up) { if (up && !on) { starts++; powered = now; stage = 0; pending = 0; reg[PEN_REG_TX_DATA] = 0; } on = up; }
static bool m_interrupt(void) { return on && !dead && pending != 0; }
static void m_sleep(unsigned ms) { now += ms; }
static const struct pen_charge_ops ops = { m_read, m_write, m_power, m_interrupt, m_sleep };
static struct pen_charge pen;

static void readings(unsigned v, unsigned i, unsigned t, unsigned soc)
{
	reg[0x70] = v & 0xff; reg[0x71] = v >> 8; reg[0x6e] = i & 0xff; reg[0x6f] = i >> 8; reg[0x7a] = t; reg[0x3a] = soc;
}
static void run(uint64_t ms, bool attached, bool allowed)
{
	for (uint64_t end = now + ms; now < end; now += 20) {
		static const uint32_t says[] = { 0x80, 2, 4, 8, 0x10 };
		if (on && stage < 5 && now - powered > 100 * (stage + 1) && !(quiet && stage > 1)) pending |= says[stage++];
		pen_charge_step(&pen, attached, allowed, now);
	}
}
static void fresh(void)
{
	memset(reg, 0, sizeof(reg)); on = dead = quiet = deaf = false; pending = 0; starts = 0; now += 100000;
	memset(&pen, 0, sizeof(pen)); pen.ops = &ops; readings(8000, 200, 38, 28);
}
static unsigned failed;
#define CHECK(name, what) do { bool ok = (what); failed += !ok; printf("%s %s (%s)\n", ok ? "pass" : "FAIL", name, pen.reason ? pen.reason : "-"); } while (0)
#define STOPPED(text) (!on && pen.state == PEN_STOPPED && pen.reason && !strcmp(pen.reason, text))

int main(void)
{
	fresh(); run(5000, true, true); CHECK("charges", on && pen.state == PEN_CHARGING && pen.soc == 28 && reg[0x92] == 0xf4 && reg[0x93] == 1);
	run(3600000, true, true); CHECK("goes on for an hour", on && starts == 1);
	run(40, false, true); CHECK("taken away", !on && pen.state == PEN_OFF);
	run(2000, true, true); CHECK("again when back", on && starts == 2);
	fresh(); run(5000, false, true); CHECK("nothing without a pen", starts == 0);
	fresh(); run(5000, true, false); CHECK("nothing in the dark", starts == 0);
	fresh(); run(5000, true, true); run(100, true, false); CHECK("dark stops", !on); run(2000, true, true); CHECK("light resumes", on);
	fresh(); quiet = true; run(20000, true, true); CHECK("no pen answers", STOPPED("no pen answered") && starts == 1);
	fresh(); dead = true; run(2000, true, true); CHECK("no chip", STOPPED("the chip does not answer"));
	fresh(); deaf = true; run(2000, true, true); CHECK("does not start", STOPPED("the transmitter did not start"));
	fresh(); reg[0x4d] = 1; run(2000, true, true); CHECK("receiving", STOPPED("the tablet itself is on a wireless charger"));
	fresh(); run(5000, true, true); dead = true; run(5000, true, true); CHECK("chip lost", STOPPED("the chip stopped answering"));
	fresh(); run(5000, true, true); readings(8000, 200, 47, 28); run(5000, true, true); CHECK("47 degrees is allowed", on); readings(8000, 200, 48, 28); run(2500, true, true); CHECK("hot", STOPPED("too hot"));
	fresh(); run(5000, true, true); readings(8000, 401, 38, 28); run(2500, true, true); CHECK("current", STOPPED("too much current"));
	fresh(); run(5000, true, true); readings(10001, 200, 38, 28); run(2500, true, true); CHECK("voltage", STOPPED("too much voltage"));
	static const unsigned faults[] = { 1, 1 << 10, 1 << 11, 1 << 12, 1 << 13, 1 << 14, 1 << 15 };
	for (unsigned i = 0; i < 7; i++) {
		fresh(); run(5000, true, true); reg[0x74] = faults[i] & 0xff; reg[0x75] = faults[i] >> 8; pending |= 1; run(40, true, true);
		CHECK("chip's fault", STOPPED("the chip reports a fault"));
	}
	run(60000, true, true); CHECK("no new start after a fault", starts == 1 && !on);
	run(40, false, true); run(2000, true, true); CHECK("new start once taken away", starts == 2 && on);
	fresh(); run(5000, true, true); reg[0x75] = 1; pending |= 1; run(40, true, true); CHECK("quiet pen is looked for", on && pen.state == PEN_LOOKING);
	run(11000, true, true); CHECK("and given up", STOPPED("no pen answered"));
	fresh(); run(5000, true, true); pending |= 0x40; run(40, true, true); CHECK("other charger", STOPPED("another charger is at the tablet"));
	fresh(); readings(8000, 200, 38, 0xff); run(25000, true, true); CHECK("level may take a while", on); run(10000, true, true); CHECK("no level", STOPPED("the pen does not say how full it is"));
	fresh(); readings(8000, 200, 38, 100); run(30000, true, true); CHECK("100% goes on a little", on); run(40000, true, true); CHECK("full", STOPPED("the pen is full"));
	fresh(); run(5000, true, true); now += 4000; run(100, true, true); CHECK("a little late", on && pen.late >= 4000); now += 6000; run(20, true, true); CHECK("too late", STOPPED("it was not looked after"));
	fresh(); readings(7200, 143, 47, 99); run(14 * 60000, true, true); CHECK("99% goes on", on); run(2 * 60000, true, true); CHECK("99% for long is full", STOPPED("the pen is full"));
	fresh(); readings(7200, 143, 47, 98); run(3600000, true, true); CHECK("98% is not full", on);
	fresh(); pen.session_ms = 60000; run(59000, true, true); CHECK("session", on); run(2000, true, true); CHECK("session over", STOPPED("the time allowed is over"));
	fresh(); pen.session_ms = 60000; for (int i = 0; i < 10; i++) { run(10000, true, true); run(100, true, false); } CHECK("dark does not add time", !on && pen.state == PEN_STOPPED);
	printf(failed ? "FAILED %u\n" : "pen_charge_test: ok\n", failed);
	return failed != 0;
}
