// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>

#include <chiaki/controller.h>
#include <chiaki/feedback.h>
#include <chiaki/feedbacksender.h>
#include <chiaki/ecdh.h>
#include <chiaki/gkcrypt.h>
#include <chiaki/session.h>
#include <chiaki/takion.h>
#include <chiaki/time.h>

#include <string.h>
#include <unistd.h>

#include "test_log.h"

#define PACKETS_MAX 8

typedef struct packets_t
{
	ChiakiFeedbackHistoryBuffer *history;
	uint8_t buf[PACKETS_MAX][0x40]; // events newest first
	size_t size[PACKETS_MAX];
	size_t count;
} Packets;

static void format_packet(void *user)
{
	Packets *packets = user;
	munit_assert_size(packets->count, <, PACKETS_MAX);
	size_t size = sizeof(packets->buf[0]);
	munit_assert_int(chiaki_feedback_history_buffer_format(packets->history, packets->buf[packets->count], &size), ==, CHIAKI_ERR_SUCCESS);
	packets->size[packets->count++] = size;
}

static void record(const ChiakiControllerState *prev, const ChiakiControllerState *now, Packets *packets)
{
	ChiakiFeedbackHistoryBuffer history;
	munit_assert_int(chiaki_feedback_history_buffer_init(&history, 0x10), ==, CHIAKI_ERR_SUCCESS);
	packets->history = &history;
	packets->count = 0;
	chiaki_feedback_history_buffer_record_state(&history, get_test_log(), prev, now, format_packet, packets);
	chiaki_feedback_history_buffer_fini(&history);
}

static MunitResult test_touchpad_click_release_before_touch_up(const MunitParameter params[], void *user)
{
	// a tap releases click and finger in the same state change; a console seeing the
	// finger lift while the click is still down keeps the finger down
	ChiakiControllerState prev, now;
	chiaki_controller_state_set_idle(&prev);
	chiaki_controller_state_start_touch(&prev, 100, 200);
	prev.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
	chiaki_controller_state_set_idle(&now);

	Packets packets;
	record(&prev, &now, &packets);
	munit_assert_size(packets.count, ==, 2);
	munit_assert_size(packets.size[0], ==, 2);
	munit_assert_uint8(packets.buf[0][0], ==, 0x80); // click up
	munit_assert_uint8(packets.buf[0][1], ==, 0x91);
	munit_assert_size(packets.size[1], ==, 5 + 2);
	munit_assert_uint8(packets.buf[1][0], ==, 0xc0); // then touch up
	return MUNIT_OK;
}

static MunitResult test_touchpad_touch_down_before_click_press(const MunitParameter params[], void *user)
{
	ChiakiControllerState prev, now;
	chiaki_controller_state_set_idle(&prev);
	chiaki_controller_state_set_idle(&now);
	chiaki_controller_state_start_touch(&now, 100, 200);
	now.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;

	Packets packets;
	record(&prev, &now, &packets);
	munit_assert_size(packets.count, ==, 2);
	munit_assert_size(packets.size[0], ==, 5);
	munit_assert_uint8(packets.buf[0][0], ==, 0xd0); // touch down
	munit_assert_size(packets.size[1], ==, 2 + 5);
	munit_assert_uint8(packets.buf[1][0], ==, 0x80); // then click press
	munit_assert_uint8(packets.buf[1][1], ==, 0xb1);
	return MUNIT_OK;
}

static MunitResult test_simultaneous_l2_r2_one_packet_each(const MunitParameter params[], void *user)
{
	// the console applies only the newest event of a packet, so L2 sharing a packet with R2 got lost
	ChiakiControllerState prev, now;
	chiaki_controller_state_set_idle(&prev);
	chiaki_controller_state_set_idle(&now);
	now.l2_state = 0xff;
	now.r2_state = 0xff;

	Packets packets;
	record(&prev, &now, &packets);
	munit_assert_size(packets.count, ==, 2);
	munit_assert_size(packets.size[0], ==, 3);
	munit_assert_uint8(packets.buf[0][1], ==, 0x86); // L2
	munit_assert_size(packets.size[1], ==, 3 + 3);
	munit_assert_uint8(packets.buf[1][1], ==, 0x87); // then R2
	return MUNIT_OK;
}

static MunitResult test_no_change_no_packet(const MunitParameter params[], void *user)
{
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);

	Packets packets;
	record(&state, &state, &packets);
	munit_assert_size(packets.count, ==, 0);
	return MUNIT_OK;
}

static MunitResult test_state_wait(const MunitParameter params[], void *user)
{
	ChiakiControllerState sent, now;
	chiaki_controller_state_set_idle(&sent);
	now = sent;
	now.gyro_x = 0.01f;
	now.orient_w = 0.99f;
	// the motion sensors alone: at most one packet per interval
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, 0), ==, CHIAKI_FEEDBACK_MOTION_INTERVAL_MS);
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, 3), ==, CHIAKI_FEEDBACK_MOTION_INTERVAL_MS - 3);
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, CHIAKI_FEEDBACK_MOTION_INTERVAL_MS), ==, 0);
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, 200), ==, 0);
	// a stick that moved goes at once, with or without motion
	now.right_x = CHIAKI_FEEDBACK_STICK_JITTER + 1;
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, 0), ==, 0);
	now = sent;
	now.left_y = -CHIAKI_FEEDBACK_STICK_JITTER - 1;
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, 1), ==, 0);
	// stick drift waits like motion, and counts from the value last sent
	now = sent;
	now.left_x = CHIAKI_FEEDBACK_STICK_JITTER;
	now.right_y = -40;
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, 2), ==, CHIAKI_FEEDBACK_MOTION_INTERVAL_MS - 2);
	sent.left_x = 30000;
	now.left_x = 30000 - CHIAKI_FEEDBACK_STICK_JITTER - 1;
	munit_assert_uint64(chiaki_feedback_sender_state_wait_ms(&sent, &now, 2), ==, 0);
	return MUNIT_OK;
}

// The sender thread itself, with a connection that cannot send: its packet numbers count the attempts.
static MunitResult test_sender_motion_rate(const MunitParameter params[], void *user)
{
	ChiakiTakion takion;
	memset(&takion, 0, sizeof(takion));
	takion.log = get_test_log();
	takion.version = 12;
	takion.sock = CHIAKI_INVALID_SOCKET;
	munit_assert_int(chiaki_mutex_init(&takion.gkcrypt_local_mutex, true), ==, CHIAKI_ERR_SUCCESS);
	uint8_t handshake_key[CHIAKI_HANDSHAKE_KEY_SIZE] = { 1, 2, 3 };
	uint8_t ecdh_secret[CHIAKI_ECDH_SECRET_SIZE] = { 4, 5, 6 };
	takion.gkcrypt_local = chiaki_gkcrypt_new(takion.log, 0, 2, handshake_key, ecdh_secret);
	munit_assert_not_null(takion.gkcrypt_local);

	ChiakiFeedbackSender sender;
	munit_assert_int(chiaki_feedback_sender_init(&sender, &takion), ==, CHIAKI_ERR_SUCCESS);
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);

	// a resting controller's motion sensors: a new value every millisecond for 400 ms
	uint64_t start = chiaki_time_now_monotonic_ms();
	while(chiaki_time_now_monotonic_ms() - start < 400)
	{
		state.gyro_x += 0.001f;
		chiaki_feedback_sender_set_controller_state(&sender, &state);
		usleep(1000);
	}
	usleep(2 * CHIAKI_FEEDBACK_MOTION_INTERVAL_MS * 1000);
	unsigned int motion_packets = sender.state_seq_num;

	// a moving stick: every change goes out
	unsigned int stick_changes = 0;
	start = chiaki_time_now_monotonic_ms();
	while(chiaki_time_now_monotonic_ms() - start < 200)
	{
		state.left_x += CHIAKI_FEEDBACK_STICK_JITTER + 1;
		stick_changes++;
		chiaki_feedback_sender_set_controller_state(&sender, &state);
		usleep(2000);
	}
	usleep(2 * CHIAKI_FEEDBACK_MOTION_INTERVAL_MS * 1000);
	unsigned int stick_packets = sender.state_seq_num - motion_packets;

	chiaki_feedback_sender_fini(&sender);
	chiaki_gkcrypt_free(takion.gkcrypt_local);
	chiaki_mutex_fini(&takion.gkcrypt_local_mutex);

	// one per interval, give or take scheduling, and the last change is not left unsent
	munit_assert_uint(motion_packets, >=, 400 / CHIAKI_FEEDBACK_MOTION_INTERVAL_MS / 2);
	munit_assert_uint(motion_packets, <=, 400 / CHIAKI_FEEDBACK_MOTION_INTERVAL_MS + 4);
	munit_assert_uint(stick_packets, >=, stick_changes / 2);
	return MUNIT_OK;
}

MunitTest tests_feedback[] = {
	{
		"/sender_motion_rate",
		test_sender_motion_rate,
		NULL,
		NULL,
		MUNIT_TEST_OPTION_NONE,
		NULL
	},
	{
		"/state_wait",
		test_state_wait,
		NULL,
		NULL,
		MUNIT_TEST_OPTION_NONE,
		NULL
	},
	{
		"/touchpad_click_release_before_touch_up",
		test_touchpad_click_release_before_touch_up,
		NULL,
		NULL,
		MUNIT_TEST_OPTION_NONE,
		NULL
	},
	{
		"/touchpad_touch_down_before_click_press",
		test_touchpad_touch_down_before_click_press,
		NULL,
		NULL,
		MUNIT_TEST_OPTION_NONE,
		NULL
	},
	{
		"/simultaneous_l2_r2_one_packet_each",
		test_simultaneous_l2_r2_one_packet_each,
		NULL,
		NULL,
		MUNIT_TEST_OPTION_NONE,
		NULL
	},
	{
		"/no_change_no_packet",
		test_no_change_no_packet,
		NULL,
		NULL,
		MUNIT_TEST_OPTION_NONE,
		NULL
	},
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};
