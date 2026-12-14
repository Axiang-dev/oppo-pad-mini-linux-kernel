/* SPDX-License-Identifier: GPL-2.0-only */
/* Ramoops-compatible, single-console writer. Layout: ram_core.c, GPL-2.0. */
struct opd_early_ring {
	u32 signature;
	u32 start;
	u32 size;
	u8 data[4096 - 12];
};

static void opd_ring_reset(struct opd_early_ring *ring)
{
	ring->signature = 0x43474244;
	ring->start = 0;
	ring->size = 0;
}

static void opd_ring_write(struct opd_early_ring *ring, const char *text,
			   unsigned int length)
{
	const unsigned int capacity = sizeof(ring->data);
	unsigned int i, start = ring->start, size = ring->size;

	for (i = 0; i < length; i++) {
		ring->data[start++] = text[i];
		if (start == capacity)
			start = 0;
		if (size < capacity)
			size++;
	}
	ring->start = start;
	ring->size = size;
}
