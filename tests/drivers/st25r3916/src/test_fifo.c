/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.14, 4.3.1, 4.3.3, 4.5
 */

/*
 * The FIFO and the passive target memory.
 *
 * FIFO load is 80h then the data, FIFO read is 9Fh then one clock-only byte
 * per byte wanted (DS12484 Table 11; DS13541 Table 12). The FIFO status
 * registers hold the byte count, 8 low bits in 1Eh and 2 high bits in 1Fh
 * bits 7:6 (DS12484 Tables 66-67; DS13541 Tables 66-67). The passive target
 * memory loads are A0h (A-config, from location 0), A8h (F-config, from 15)
 * and ACh (TSN, from 36), DS12484 Tables 7 and 11; DS13541 Tables 8 and 12.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "test_common.h"

static uint8_t pattern[ST25R3916_FIFO_SIZE + 1];

static void fill_pattern(uint8_t seed)
{
	for (size_t i = 0; i < sizeof(pattern); i++) {
		pattern[i] = (uint8_t)(seed + i * 7);
	}
}

static void expect_fifo(const struct test_chip *chip, const uint8_t *want, size_t len)
{
	static uint8_t got[ST25R3916_FIFO_SIZE];
	size_t count = st25r3916_emul_fifo_peek(chip->emul, got, sizeof(got));

	zassert_equal(count, len, "%s: FIFO holds %zu bytes, want %zu", chip->name, count, len);
	zassert_mem_equal(got, want, len, "%s: FIFO %s, want %s", chip->name, test_hex(got, len),
			  test_hex(want, len));
}

static void expect_fifo_status(const struct test_chip *chip, uint8_t want1, uint8_t want2)
{
	uint8_t status[2] = {0};

	zassert_ok(st25r3916_reg_read_burst(chip->dev, ST25R3916_REG_FIFO_STATUS_1, status, 2));
	zassert_equal(status[0], want1, "%s: FIFO status 1 %02x, want %02x", chip->name, status[0],
		      want1);
	zassert_equal(status[1], want2, "%s: FIFO status 2 %02x, want %02x", chip->name, status[1],
		      want2);
}

TEST_BUS(st25r3916_fifo, test_fifo_load_frame)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		static const uint8_t data[] = {0x26, 0x93, 0x20, 0x00, 0xFF};

		test_enable_oscillator(chip);
		zassert_ok(st25r3916_fifo_load(chip->dev, data, sizeof(data)));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, ST25R3916_SPI_FIFO_LOAD, 0x26, 0x93, 0x20, 0x00, 0xFF);
		expect_fifo(chip, data, sizeof(data));
	}
}

TEST_BUS(st25r3916_fifo, test_fifo_load_of_a_full_fifo)
{
	static uint8_t want[1 + ST25R3916_FIFO_SIZE];

	fill_pattern(3);
	want[0] = ST25R3916_SPI_FIFO_LOAD;
	memcpy(&want[1], pattern, ST25R3916_FIFO_SIZE);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		test_enable_oscillator(chip);
		zassert_ok(st25r3916_fifo_load(chip->dev, pattern, ST25R3916_FIFO_SIZE));
		test_expect_frames(chip, 1);
		test_expect_frame(chip, 0, want, sizeof(want), sizeof(want));
		expect_fifo(chip, pattern, ST25R3916_FIFO_SIZE);
		/* 512 = 10 0000 0000b: fifo_b9:8 = 10b. */
		expect_fifo_status(chip, 0x00, FIELD_PREP(ST25R3916_FIELD_FIFO_B_9_8, 2));
	}
}

TEST_BUS(st25r3916_fifo, test_fifo_status_counts_and_data_come_back_in_order)
{
	static uint8_t got[300];

	fill_pattern(0x40);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		test_enable_oscillator(chip);
		zassert_ok(st25r3916_fifo_load(chip->dev, pattern, 100));
		zassert_ok(st25r3916_fifo_load(chip->dev, &pattern[100], 200));
		/* 300 = 1 0010 1100b. */
		expect_fifo_status(chip, 0x2C, FIELD_PREP(ST25R3916_FIELD_FIFO_B_9_8, 1));

		memset(got, 0, sizeof(got));
		zassert_ok(st25r3916_fifo_read(chip->dev, got, sizeof(got)));
		TEST_EXPECT_FRAME_HEAD(chip, 0, 1 + sizeof(got), ST25R3916_SPI_FIFO_READ);
		zassert_mem_equal(got, pattern, sizeof(got), "%s: read %s, want %s", chip->name,
				  test_hex(got, sizeof(got)), test_hex(pattern, sizeof(got)));
		expect_fifo_status(chip, 0x00, 0x00);
	}
}

TEST_BUS(st25r3916_fifo, test_fifo_read_frame)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		static const uint8_t data[] = {0x04, 0x00, 0x5A};
		uint8_t got[3] = {0};

		test_enable_oscillator(chip);
		zassert_equal(st25r3916_emul_fifo_fill(chip->emul, data, sizeof(data)), 3);
		zassert_ok(st25r3916_fifo_read(chip->dev, got, sizeof(got)));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 4, ST25R3916_SPI_FIFO_READ);
		zassert_mem_equal(got, data, sizeof(data), "%s: read %s", chip->name,
				  test_hex(got, sizeof(got)));
		zassert_equal(st25r3916_emul_fifo_peek(chip->emul, got, 0), 0);
	}
}

TEST_BUS(st25r3916_fifo, test_fifo_read_past_the_end_gives_zeros)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		static const uint8_t data[] = {0xAB, 0xCD};
		uint8_t got[4] = {0xEE, 0xEE, 0xEE, 0xEE};

		test_enable_oscillator(chip);
		zassert_equal(st25r3916_emul_fifo_fill(chip->emul, data, sizeof(data)), 2);
		zassert_ok(st25r3916_fifo_read(chip->dev, got, sizeof(got)));
		zassert_mem_equal(got, ((uint8_t[]){0xAB, 0xCD, 0x00, 0x00}), 4, "%s: read %s",
				  chip->name, test_hex(got, sizeof(got)));
		/* Reading an empty FIFO sets fifo_unf. */
		expect_fifo_status(chip, 0x00, ST25R3916_BIT_FIFO_UNF);
	}
}

static const struct {
	enum st25r3916_pt_area area;
	uint8_t mode;
	size_t start;
	size_t len;
} pt_areas[] = {
	{ST25R3916_PT_AREA_A_CONFIG, ST25R3916_SPI_PT_MEMORY_LOAD_A_CONFIG,
	 ST25R3916_PT_MEMORY_A_CONFIG_START, ST25R3916_PT_MEMORY_A_CONFIG_LEN},
	{ST25R3916_PT_AREA_F_CONFIG, ST25R3916_SPI_PT_MEMORY_LOAD_F_CONFIG,
	 ST25R3916_PT_MEMORY_F_CONFIG_START, ST25R3916_PT_MEMORY_F_CONFIG_LEN},
	{ST25R3916_PT_AREA_TSN, ST25R3916_SPI_PT_MEMORY_LOAD_TSN, ST25R3916_PT_MEMORY_TSN_START,
	 ST25R3916_PT_MEMORY_TSN_LEN},
};

TEST_BUS(st25r3916_fifo, test_pt_memory_load_frames)
{
	uint8_t want[1 + ST25R3916_PT_MEMORY_SIZE];

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		test_enable_oscillator(chip);
		for (size_t j = 0; j < ARRAY_SIZE(pt_areas); j++) {
			fill_pattern(0x10 * (j + 1));
			want[0] = pt_areas[j].mode;
			memcpy(&want[1], pattern, pt_areas[j].len);

			zassert_ok(st25r3916_pt_memory_load(chip->dev, pt_areas[j].area, pattern,
							    pt_areas[j].len));
			test_expect_frames(chip, j + 1);
			test_expect_frame(chip, 0, want, 1 + pt_areas[j].len, 1 + pt_areas[j].len);
		}
	}
}

TEST_BUS(st25r3916_fifo, test_pt_memory_areas_land_at_their_locations)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t want[ST25R3916_PT_MEMORY_SIZE] = {0};
		uint8_t got[ST25R3916_PT_MEMORY_SIZE];

		test_enable_oscillator(chip);

		/* Each area on its own, in an order that shows any overlap. */
		for (size_t n = 0; n < ARRAY_SIZE(pt_areas); n++) {
			size_t j = ARRAY_SIZE(pt_areas) - 1 - n;

			fill_pattern(0x31 * (j + 1));
			zassert_ok(st25r3916_pt_memory_load(chip->dev, pt_areas[j].area, pattern,
							    pt_areas[j].len));
			memcpy(&want[pt_areas[j].start], pattern, pt_areas[j].len);

			st25r3916_emul_pt_memory_get(chip->emul, got);
			zassert_mem_equal(got, want, sizeof(want),
					  "%s: after area %zu: %s ... %s ... %s", chip->name, j,
					  test_hex(got, 15), test_hex(&got[15], 21),
					  test_hex(&got[36], 12));
		}

		/* Reloading the slot numbers leaves the rest alone. */
		fill_pattern(0xC0);
		zassert_ok(st25r3916_pt_memory_load(chip->dev, ST25R3916_PT_AREA_TSN, pattern, 4));
		memcpy(&want[ST25R3916_PT_MEMORY_TSN_START], pattern, 4);
		st25r3916_emul_pt_memory_get(chip->emul, got);
		zassert_mem_equal(got, want, sizeof(want), "%s: after TSN reload: %s", chip->name,
				  test_hex(&got[36], 12));
	}
}

TEST_BUS(st25r3916_fifo, test_fifo_and_pt_memory_refuse_bad_lengths)
{
	uint8_t buf[ST25R3916_FIFO_SIZE + 1] = {0};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		test_enable_oscillator(chip);
		zassert_equal(st25r3916_fifo_load(chip->dev, buf, 0), -EINVAL);
		zassert_equal(st25r3916_fifo_load(chip->dev, buf, ST25R3916_FIFO_SIZE + 1),
			      -EINVAL);
		zassert_equal(st25r3916_fifo_read(chip->dev, buf, 0), -EINVAL);
		zassert_equal(st25r3916_fifo_read(chip->dev, buf, ST25R3916_FIFO_SIZE + 1),
			      -EINVAL);

		for (size_t j = 0; j < ARRAY_SIZE(pt_areas); j++) {
			zassert_equal(st25r3916_pt_memory_load(chip->dev, pt_areas[j].area, buf, 0),
				      -EINVAL, "area %zu", j);
			zassert_equal(st25r3916_pt_memory_load(chip->dev, pt_areas[j].area, buf,
							       pt_areas[j].len + 1),
				      -EINVAL, "area %zu", j);
		}

		zassert_equal(
			st25r3916_pt_memory_load(chip->dev, (enum st25r3916_pt_area)3, buf, 1),
			-EINVAL);
		zassert_equal(
			st25r3916_pt_memory_load(chip->dev, (enum st25r3916_pt_area)0xFF, buf, 1),
			-EINVAL);

		test_expect_frames(chip, 0);
	}
}

ZTEST_SUITE(st25r3916_fifo, NULL, test_setup, test_before, test_after, NULL);
