/* Part of the loader (included by loader.c, not compiled alone): optional Qualcomm storage and memory clock readings. */
#ifdef RAM_STORAGE_CLOCKS
/*
 * The prefixes of Qualcomm's EFIClock.h and EFIDDRGetConfig.h on Gram.
 * No clock enable, rate change or UFS controller command. The frequency
 * counter can use a debug mux, so ask for it only before XNU starts.
 */
struct ufs_clock_proto {
	uint64_t version;
	efi_status (EFIAPI *get_id)(struct ufs_clock_proto *, const char *, uintptr_t *);
	void *enable, *disable, *enabled;
	efi_status (EFIAPI *is_on)(struct ufs_clock_proto *, uintptr_t, uint8_t *);
	void *set_freq;
	efi_status (EFIAPI *get_freq)(struct ufs_clock_proto *, uintptr_t, uint32_t *);
	efi_status (EFIAPI *calc_freq)(struct ufs_clock_proto *, uintptr_t, uint32_t *);
};
struct ufs_ddr_proto {
	uint64_t revision;
	void *details, *table;
	efi_status (EFIAPI *current)(struct ufs_ddr_proto *, uint32_t *);
	void *set_freq;
	efi_status (EFIAPI *maximum)(struct ufs_ddr_proto *, uint32_t *);
};
static struct {
	struct ufs_ddr_proto *proto;
	uint64_t count, low, high;
} ufs_ddr;

static uint32_t
ufs_ddr_sample(void)
{
	uint32_t current = 0;
	struct ufs_ddr_proto *p = ufs_ddr.proto;
	if (!p || EFI_ERROR(p->current(p, &current)) || !current) return 0;
	if (!ufs_ddr.count || current < ufs_ddr.low) ufs_ddr.low = current;
	if (current > ufs_ddr.high) ufs_ddr.high = current;
	ufs_ddr.count++;
	return current;
}

static void
ufs_clock_survey(void)
{
	static const efi_guid clock_guid = {
		0x241afae6, 0x885f, 0x4f6c, {0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5}
	};
	static const efi_guid ddr_guid = {
		0x1a7c0eb8, 0x5646, 0x45f7, {0xab, 0x20, 0xea, 0xe5, 0xda, 0x46, 0x40, 0xa2}
	};
	static const char *const names[] = {
		"gcc_ufs_phy_axi_clk", "gcc_ufs_phy_unipro_core_clk", "gcc_ufs_phy_ice_core_clk",
		"gcc_ufs_phy_rx_symbol_0_clk", "gcc_ufs_phy_tx_symbol_0_clk"
	};
	struct ufs_clock_proto *c = NULL;
	struct ufs_ddr_proto *p = NULL;
	ufs_ddr.proto = NULL;
	ufs_ddr.count = ufs_ddr.low = ufs_ddr.high = 0;
	if (!EFI_ERROR(BS->locate_protocol(&ddr_guid, NULL, (void **)&p)) && p &&
	    p->revision == 0x30000 && p->current && p->maximum) {
		uint32_t maximum = 0;
		if (EFI_ERROR(p->maximum(p, &maximum))) maximum = 0;
		ufs_ddr.proto = p;
		/* The two getters can use different units. Keep their raw values. */
		print("ufs-clock: ddr current_raw %d maximum_raw %d\n",
		    (uint64_t)ufs_ddr_sample(), (uint64_t)maximum);
	} else {
		print("ufs-clock: no supported DDR protocol\n");
	}
	if (EFI_ERROR(BS->locate_protocol(&clock_guid, NULL, (void **)&c)) || !c ||
	    c->version != 0x10007 || !c->get_id || !c->is_on || !c->get_freq) {
		print("ufs-clock: no supported clock protocol\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
		uintptr_t id = 0;
		uint32_t configured = 0, measured = 0;
		uint8_t on = 0;
		if (EFI_ERROR(c->get_id(c, names[i], &id)) || EFI_ERROR(c->is_on(c, id, &on))) {
			print("ufs-clock: %s unavailable\n", names[i]);
			continue;
		}
		if (EFI_ERROR(c->get_freq(c, id, &configured))) configured = 0;
		if (on && c->calc_freq && EFI_ERROR(c->calc_freq(c, id, &measured))) measured = 0;
		print("ufs-clock: %s on %d configured_hz %d measured_hz %d\n",
		    names[i], (uint64_t)on, (uint64_t)configured, (uint64_t)measured);
	}
}
#endif
