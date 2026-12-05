#include "pifire/common.h"
#include "probes/shh.h"
#include "probes/tempq.h"
#include "unity.h"
#include <math.h>

void setUp(void) {}
void tearDown(void) {}

/* PT-1000-Ideal profile from probes.json */
static const pf_shh pt1000 = { 0.05966017913127897, -0.01048654943772497, 4.987389532180097e-05 };
/* TWPS00 (Thermoworks Pro) */
static const pf_shh twps = { 0.00073431401, 0.0002157437, 9.515686e-08 };

static void test_roundtrip(void)
{
	for (double c = 20; c <= 300; c += 20) {
		double r = pf_shh_c_to_ohms(c, &pt1000);
		double back = pf_shh_ohms_to_c(r, &pt1000);
		TEST_ASSERT_DOUBLE_WITHIN(0.05, c, back);
	}
	for (double c = 20; c <= 120; c += 10) {
		double r = pf_shh_c_to_ohms(c, &twps);
		TEST_ASSERT_DOUBLE_WITHIN(0.05, c, pf_shh_ohms_to_c(r, &twps));
	}
}

static void test_divider(void)
{
	/* 10k divider, 3.28 V: 10k probe -> 1.64 V midpoint */
	TEST_ASSERT_DOUBLE_WITHIN(1, 10000, pf_shh_mv_to_ohms(1640, 10000, 3.28));
	TEST_ASSERT_TRUE(pf_shh_mv_to_ohms(0, 10000, 3.28) < 0);          /* short */
	TEST_ASSERT_TRUE(pf_shh_mv_to_ohms(3400, 10000, 3.28) < 0);       /* above reference */
	/* An unplugged probe leaves the divider's pull-up holding the input at the rail. This used to
	 * come back as megohms, which for a thermistor is indistinguishable from a very cold probe, so
	 * an empty jack could be reported as a temperature. There is no reading; it must say so. */
	TEST_ASSERT_TRUE_MESSAGE(pf_shh_mv_to_ohms(3279, 10000, 3.28) < 0, "an open jack is not a reading");
	TEST_ASSERT_TRUE_MESSAGE(pf_shh_mv_to_ohms(3280, 10000, 3.28) < 0, "nor is one sitting exactly at the rail");
	/* a probe that is genuinely there still reads, right up to the edge of the range */
	TEST_ASSERT_TRUE(pf_shh_mv_to_ohms(3200, 10000, 3.28) > 1e5);
}

/* A grill sitting outside in winter is below freezing, and its ambient probe is reading the truth.
 * The accepted range used to stop at 0 F and threw those readings away as faults. */
static void test_winter_readings_are_accepted(void)
{
	double cold = pf_shh_c_to_ohms(-20.0, &twps);     /* -4 F */
	TEST_ASSERT_TRUE(cold > 0);
	double back = pf_shh_ohms_to_c(cold, &twps);
	TEST_ASSERT_FALSE_MESSAGE(isnan(back), "a probe at -4 F is a reading, not a fault");
	TEST_ASSERT_DOUBLE_WITHIN(0.5, -20.0, back);
	/* and something far outside any probe's range is still rejected */
	TEST_ASSERT_TRUE(isnan(pf_shh_ohms_to_c(1e12, &twps)));
}

static void test_sanity_clamp(void)
{
	TEST_ASSERT_TRUE(isnan(pf_shh_ohms_to_c(1e12, &twps)));  /* below 0 F */
}

static void test_solve(void)
{
	double t1 = 25, t2 = 100, t3 = 200;
	double r1 = pf_shh_c_to_ohms(t1, &pt1000), r2 = pf_shh_c_to_ohms(t2, &pt1000), r3 = pf_shh_c_to_ohms(t3, &pt1000);
	pf_shh out;
	TEST_ASSERT_EQUAL_INT(0, pf_shh_solve(t1, r1, t2, r2, t3, r3, &out));
	TEST_ASSERT_DOUBLE_WITHIN(1e-6, pt1000.A, out.A);
	TEST_ASSERT_DOUBLE_WITHIN(1e-6, pt1000.B, out.B);
	TEST_ASSERT_DOUBLE_WITHIN(1e-8, pt1000.C, out.C);
}

static void test_tempq_rejects_spike(void)
{
	pf_tempq q;
	pf_tempq_init(&q);
	double v = 0, now = 0;
	for (int i = 0; i < 12; i++) v = pf_tempq_push(&q, 100.0, now += 0.25);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, 100.0, v);

	/* one wrong reading, then the truth again: the median never lets it reach the average */
	v = pf_tempq_push(&q, 140.0, now += 0.25);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, 100.0, v);
	for (int i = 0; i < 4; i++) v = pf_tempq_push(&q, 100.0, now += 0.25);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, 100.0, v);

	/* two wrong readings in a row are still outnumbered inside the median window */
	v = pf_tempq_push(&q, 300.0, now += 0.25);
	v = pf_tempq_push(&q, 295.0, now += 0.25);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, 100.0, v);
	for (int i = 0; i < 6; i++) v = pf_tempq_push(&q, 100.0, now += 0.25);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, 100.0, v);

	/* slow real change tracks */
	for (int i = 1; i <= 10; i++) v = pf_tempq_push(&q, 100.0 + i * 0.5, now += 0.25);
	TEST_ASSERT_TRUE(v > 101.5);
}

/* The startup ramp is the fastest thing a grill really does, and the original filter stopped
 * updating while it happened because the climb itself blew past its standard-deviation gate. It
 * must track the ramp, and must still drop a spike sitting on top of one. */
static void test_tempq_tracks_a_fast_ramp(void)
{
	pf_tempq q;
	pf_tempq_init(&q);
	pf_tempq_limits(&q, 3.0, 10.0);   /* the pit's gate */
	double v = 0, now = 0;
	for (int i = 0; i < 12; i++) v = pf_tempq_push(&q, 40.0, now += 0.25);

	double truth = 40.0;
	for (int i = 0; i < 60; i++) {           /* 0.5 C per sample at 4 Hz: 2 C/s, 3.6 F/s, a hard startup */
		truth += 0.5;
		v = pf_tempq_push(&q, truth, now += 0.25);
	}
	/* it follows, a little behind: the lag is the two filter stages, not a freeze */
	TEST_ASSERT_TRUE_MESSAGE(v > truth - 5.0, "the filter should track a fast ramp, not stall");
	TEST_ASSERT_TRUE_MESSAGE(v < truth, "the filter should lag slightly, never lead");
	TEST_ASSERT_FALSE_MESSAGE(q.unstable, "a real ramp is not held back");
	double before = v;

	/* a spike on top of the ramp is dropped, and the ramp carries on */
	truth += 0.5;
	v = pf_tempq_push(&q, truth + 120.0, now += 0.25);
	TEST_ASSERT_TRUE_MESSAGE(v < before + 10.0, "a spike during a ramp must not reach the output");
	for (int i = 0; i < 5; i++) { truth += 0.5; v = pf_tempq_push(&q, truth, now += 0.25); }
	TEST_ASSERT_TRUE(v > before);
	TEST_ASSERT_TRUE(v < truth);
}

/* The gate. The pit read 227 F and 178 F three seconds apart on this grill, which no sheathed probe
 * can do, and showed it. A level the filter cannot have reached is followed at the probe's own
 * pace and marked unstable; if it is still there after the hold, it is the grill and is believed;
 * if it was a burst, the reported value never went far. */
static void test_tempq_gate_holds_a_run_away_and_believes_one_that_lasts(void)
{
	pf_tempq q;
	pf_tempq_init(&q);
	pf_tempq_limits(&q, 3.0, 10.0);
	double v = 0, now = 0;
	for (int i = 0; i < 12; i++) v = pf_tempq_push(&q, 100.0, now += 0.25);
	/* a six-second burst reading 27 C high, every sample: too many for the median, too long for the mean */
	double peak = v;
	for (int i = 0; i < 24; i++) { v = pf_tempq_push(&q, 127.0, now += 0.25); if (v > peak) peak = v; }
	TEST_ASSERT_TRUE_MESSAGE(q.unstable, "a reading running away faster than the probe can is not believed");
	TEST_ASSERT_TRUE_MESSAGE(peak < 100.0 + 3.0 * 6.0 + 0.01, "and the reported value climbs no faster than the slew");
	/* the burst ends: the value comes back, and the flag clears once the filter agrees */
	for (int i = 0; i < 40; i++) v = pf_tempq_push(&q, 100.0, now += 0.25);
	TEST_ASSERT_DOUBLE_WITHIN(0.5, 100.0, v);
	TEST_ASSERT_FALSE(q.unstable);
	/* a step that lasts: after the hold it is taken whole */
	for (int i = 0; i < 44; i++) v = pf_tempq_push(&q, 160.0, now += 0.25);   /* eleven seconds */
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.01, 160.0, v, "a change that outlasts the hold is the grill");
	TEST_ASSERT_FALSE(q.unstable);
	/* a reset keeps the limits */
	pf_tempq_reset(&q);
	TEST_ASSERT_DOUBLE_WITHIN(1e-9, 3.0, q.slew_c_s);
}

/* The conversion chain, checked end to end against the grill's own configuration: a PT-1000 on a
 * 1 k divider from 3.28 V, read by an ADS1115 at +/-4.096 V. Every step of this was verified
 * against a live reading of 1335 ohm showing 168.3 F. */
static void test_the_whole_chain_at_the_real_operating_point(void)
{
	const pf_shh pt1000_oem = { 0.04136906456, -0.00677987613, 2.760294589e-05 };
	const double Rd = 1000.0, Vs = 3.28;

	/* resistance to temperature */
	double c = pf_shh_ohms_to_c(1335.0, &pt1000_oem);
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.5, 75.9, c, "1335 ohm on this probe is about 168 F");

	/* and back out through the divider to what the ADC actually sees */
	double vo = Vs * 1335.0 / (Rd + 1335.0);
	TEST_ASSERT_DOUBLE_WITHIN(0.002, 1.8767, vo);
	TEST_ASSERT_DOUBLE_WITHIN(0.6, 1335.0, pf_shh_mv_to_ohms(vo * 1000.0, Rd, Vs));

	/* one ADC count is 125 uV; at this operating point that has to be a small fraction of a degree,
	 * or the readings would be stepping rather than moving */
	double per_count = pf_shh_mv_to_ohms((vo + 0.000125) * 1000.0, Rd, Vs) - 1335.0;
	double c2 = pf_shh_ohms_to_c(1335.0 + per_count, &pt1000_oem);
	TEST_ASSERT_TRUE_MESSAGE((c2 - c) * 9 / 5 < 0.2, "one ADC count must be well under a fifth of a degree");

	/* The curve has to rise with resistance across every reading the conversion accepts, or a
	 * hotter pit could read colder. Outside that band it returns NAN by design, and where the band
	 * ends is worth knowing: it is the highest temperature this probe can report at all. */
	double last = -999, hottest = 0;
	int inband = 0;
	for (double r = 950; r <= 3400; r += 5) {
		double t = pf_shh_ohms_to_c(r, &pt1000_oem);
		if (isnan(t)) continue;
		TEST_ASSERT_TRUE_MESSAGE(t > last, "the probe curve must rise with resistance");
		last = t; hottest = t; inband++;
	}
	printf("PT-1000-OEM: %d readings in band, top of range %.0f F\n", inband, hottest * 9 / 5 + 32);
	TEST_ASSERT_TRUE_MESSAGE(hottest * 9 / 5 + 32 > 550, "the probe must cover the whole grill range");
}

/* An unplugged pit probe sits at the rail, and when the rail is a little under the configured
 * reference that is tens of kilohms rather than an open circuit. The PT-1000 fits turn round out
 * there and come back through ordinary temperatures; none of it may be reported as a reading. */
static void test_an_unplugged_rtd_is_not_a_temperature(void)
{
	const pf_shh pt1000_oem = { 0.04136906456, -0.00677987613, 2.760294589e-05 };
	const double Rd = 1000.0, Vs = 3.28;
	for (double sag_mv = 5; sag_mv <= 300; sag_mv += 5) {
		double ohms = pf_shh_mv_to_ohms(Vs * 1000.0 - sag_mv, Rd, Vs);
		TEST_ASSERT_TRUE(ohms > 9000);
		TEST_ASSERT_TRUE_MESSAGE(isnan(pf_shh_ohms_to_c(ohms, &pt1000_oem)), "an open pit jack must not read as a temperature");
	}
	/* and the working range is untouched */
	TEST_ASSERT_FALSE(isnan(pf_shh_ohms_to_c(1000.0, &pt1000_oem)));
	TEST_ASSERT_FALSE(isnan(pf_shh_ohms_to_c(2200.0, &pt1000_oem)));
}

int main(void)
{
	UNITY_BEGIN();
	RUN_TEST(test_roundtrip);
	RUN_TEST(test_divider);
	RUN_TEST(test_winter_readings_are_accepted);
	RUN_TEST(test_an_unplugged_rtd_is_not_a_temperature);
	RUN_TEST(test_the_whole_chain_at_the_real_operating_point);
	RUN_TEST(test_sanity_clamp);
	RUN_TEST(test_solve);
	RUN_TEST(test_tempq_rejects_spike);
	RUN_TEST(test_tempq_tracks_a_fast_ramp);
	RUN_TEST(test_tempq_gate_holds_a_run_away_and_believes_one_that_lasts);
	return UNITY_END();
}
