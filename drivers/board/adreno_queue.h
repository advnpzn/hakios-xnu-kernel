/* An A6xx with its own power sequence can hand the running command processor
 * to the shared HakiosGPU service. The GMU and power controls stay with the
 * driver that started them. No user pointers or physical addresses cross here. */
#ifndef HAKIOS_ADRENO_QUEUE_H
#define HAKIOS_ADRENO_QUEUE_H

struct adreno_queue {
	struct gpu_space *space;
	vm_offset_t registers, context_base;
	vm_offset_t ring, scratch;
	uint32_t ring_words, cursor, scratch_address;
	uint32_t chip_id, speed_bin, khz, gmem_base, gmem_bytes, highest_bank_bit;
	bool (*powered)(void);
	bool (*healthy)(void);
	/* Optional power management remains with the GMU owner. submitted
	 * runs under the queue lock and must neither sleep nor wait for I/O. */
	void (*submitted)(uint32_t fence, uint64_t completed_ticks);
	uint32_t (*measured_mhz)(void);
	void (*report)(void);
	void (*stop)(uint32_t cursor);
	void (*quiesce)(void);
};

bool hakios_gpu_claim(const struct adreno_queue *queue);
bool hakios_gpu_publish(const struct adreno_queue *queue);

#endif
