/*
 * MT6897 session/join, adapted from HakiOS MT6768 redwood_mtkwifi.c (4711c190).
 * Firmware ABI sizes and TX/RX v2: MiCode gen4m soc7_0/nic_connac2x_{tx,rx}.h.
 * Included by tb375fc_wifi.h with the radio mutex held. No credentials are logged.
 */
#include <sys/random.h>
#include "lx_wpa.c"
#define WJ_WTBL_AP 1
#define WJ_WTBL_BMC 2
static struct {
    bool joined, secure, keyed, linked, handshake;
    uint8_t pairwise_in[16], group_in[32];
    unsigned group_in_length, group_in_index;
    uint8_t bssid[6], rsn[22];
    unsigned rsn_length, channel;
    uint16_t aid, operational, basic;
    uint8_t phy, group_cipher;
    struct hakios_sta_bss bss;
    struct lx_wpa wpa;
    uint32_t eapol_said;
} wj_net;
static struct {
    unsigned clear, dropped_said, broadcast, unicast, arp, tcp, udp, other, mgmt;
    uint8_t last_mgmt[4];
} wj_st;
static unsigned wj_rx_ethernets, wj_rx_dropped, wj_tx_frames, wj_tx_dropped;
static bool wj_tx_ok;
#define wj_ms() ((uint32_t)b_uptime_ms())
#define wj_wait w_wait_evt
#define wj_bss_active w_bss_activate
static void wj_log(const char *fmt, ...)
{
    char line[400]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
    printf("tb375fc-wifi: %s\n", line);
}
static uint8_t wj_cmd(uint8_t cid, bool set, const void *body, uint32_t len)
{
    uint8_t seq = w_cmd(cid, set, body, len); wj_tx_ok = seq != 0; return seq;
}
static int wj_pump(uint8_t eid, uint8_t seq, uint8_t *body, uint32_t room)
{
    int ring, got;
    for (unsigned k = 0; k < 64 && (got = w_rx_poll(w_frame, sizeof(w_frame), &ring)) >= 0; k++) {
        w_pk_last_ring = ring;
        int n = w_rx_packet(w_frame, got, eid, seq, body, room);
        if (n >= 0) return n;
    }
    return -1;
}
#define CMD_ID_ADD_REMOVE_KEY           0x07
#define CMD_ID_SET_BSS_INFO             0x12
#define CMD_ID_UPDATE_STA_RECORD        0x13
#define CMD_ID_REMOVE_STA_RECORD        0x14
#define CMD_ID_INDICATE_PM_BSS_CONNECTED 0x16
#define CMD_ID_CH_PRIVILEGE             0x1c
#define EVENT_ID_CH_PRIVILEGE           0x10
#define WJ_TOKEN_BASE                   0x100   /* (the MSDU IDs of ours: a TX 0 slot each) */


static struct {
	bool full;
	uint8_t subtype;
	uint16_t length;
	uint8_t frame[512];
} wj_mgmt;

/*
 * The long TXD (nic_txd_v1_compose): the byte count (the TXD's 32 and the frame), the EtherType's offset, the port
 * and queue (MCU's queue 1 for TC4, else the LMAC's AC0), the WTBL entry, the header's format (802.11 of 24 bytes
 * or Ethernet II), the packet format (2, a command, for management frames: UNIFIED_MAC_TX_FORMAT), the frame's type,
 * 15 tries, protection, and for management frames the sequence number the host gave (MSDU_OPT_MANUAL_SN).
 */
static uint16_t
wj_lowest_rate(void)                    /* the BSS's lowest basic rate (nicTxSetupBssDefaultRate) */
{
	return wj_net.channel > 14 ? 0x4b /* RATE_OFDM_6M */ : 0x00 /* RATE_CCK_1M_LONG */;
}

static void
wj_txd(uint8_t *txd, const uint8_t *frame, uint32_t length, bool management, bool to_mcu,
    uint8_t wlan, bool protect, uint16_t sn)
{
    uint32_t d[8] = { 0 };
    /* nic_connac2x_tx.h: PSE header is 8 B, MCU Q0, long TXD v2. */
    d[0] = (32 + length) | ((management ? 16u : 10u) << 16) | ((to_mcu ? 2u : 0u) << 23);
    d[1] = wlan | (management ? (12u << 11) | (2u << 16) : 1u << 15) | (1u << 31);
    d[2] = (1u << 31) | (management ? ((frame[0] >> 4) | (((frame[0] >> 2) & 3) << 4)) : 2u << 4);
    d[3] = (15u << 11) | (protect ? 2u : 0u);
    if (management) d[3] |= ((uint32_t)(sn & 0xfff) << 16) | (1u << 31);
    d[6] = (uint32_t)wj_lowest_rate() << 16;
    d[7] = (d[2] & 0x3f) << 16;
    memcpy(txd, d, sizeof(d));
}

/*
 * A management frame or EAPOL, as nicTxCmd sends them (COMMAND_TYPE_MANAGEMENT_FRAME, _SECURITY_FRAME): the TXD and
 * the frame behind it, in one piece, into TX 15 (halWpdmaWriteCmd) -- not the data path's TXP (run 448: three
 * Authentication frames that way, none answered).
 */
static bool
wj_tx_command_frame(const uint8_t *frame, uint32_t length, bool management, uint8_t wlan, uint16_t sn)
{
    uint32_t buffer[512] = { 0 };
    if (32 + length > sizeof(buffer)) return false;
    wj_txd((uint8_t *)buffer, frame, length, management, true, wlan, false, sn);
    memcpy((uint8_t *)buffer + 32, frame, length);
    bool ok = w_tx_cmd(buffer, 32 + length) == 0;
    bzero(buffer, sizeof(buffer));
    return ok;
}

/*
 * One data frame onto TX 0: TXD and TXP into the slot's buffer, the frame behind them, and only the 64 bytes of the
 * two given to the DMA (the frame is fetched through the TXP's pointer: halWpdmaWriteMsdu).
 */
static bool
wj_tx_msdu(const uint8_t *frame, uint32_t length, bool management, bool to_mcu, uint8_t wlan, bool protect)
{
    uint32_t slot = W_RD(WFD + 0x308) & 0xfff, next = (slot + 1) % W_TX0N;
    if (slot >= W_TX0N || length == 0 || length > HAKIOS_NET_FRAME_MAX) { wj_tx_dropped++; return false; }
    /* TXP memory is retained until power-down; only 64 B go to WFDMA, PLE fetches the MSDU. */
    if (w_tx0_used[slot]) { wj_tx_dropped++; return false; }
    uint32_t b = W_TX0B_OFF + 0x800 * slot, d = W_TX0D_OFF + 16 * slot;
    uint32_t head[16] = { 0 };
    wj_txd((uint8_t *)head, frame, length, management, to_mcu, wlan, protect, 0);
    head[8] = (0x100u + slot) | 0x8000u;
    head[10] = (uint32_t)(W_DMA_PA + b + 64);
    head[11] = length | 0x8000u;
    for (unsigned i = 0; i < 16; i++) D_WR(b + 4 * i, head[i]);
    for (unsigned i = 0; i < (length + 3) / 4; i++) {
        uint32_t v = 0;
        for (unsigned j = 0; j < 4 && 4 * i + j < length; j++) v |= (uint32_t)frame[4 * i + j] << (8 * j);
        D_WR(b + 64 + 4 * i, v);
    }
    D_WR(d, (uint32_t)(W_DMA_PA + b)); D_WR(d + 8, 0); D_WR(d + 12, 0);
    D_WR(d + 4, (64u << 16) | (1u << 30));
    __asm__ volatile("dsb sy" ::: "memory");
    wj_tx_frames++;
    w_tx0_used[slot] = 1; W_WR(WFD + 0x308, next);
    return W_POLL(WFD + 0x30c, 0xfff, next, 200, 100) == 0;
}

static uint16_t wj_mgmt_seq;

static bool
wj_tx_mgmt(uint8_t subtype, const uint8_t *body, uint32_t body_length)
{
	static uint8_t frame[512];

	if (24 + body_length > sizeof(frame)) {
		return false;
	}
	bzero(frame, 24);
	frame[0] = (uint8_t)(subtype << 4);
	memcpy(frame + 4, wj_net.bssid, 6);
	memcpy(frame + 10, w_mac, 6);
	memcpy(frame + 16, wj_net.bssid, 6);
	wj_mgmt_seq = (uint16_t)((wj_mgmt_seq + 1) & 0xfff);
	frame[22] = (uint8_t)(wj_mgmt_seq << 4);
	frame[23] = (uint8_t)(wj_mgmt_seq >> 4);
	memcpy(frame + 24, body, body_length);
	return wj_tx_command_frame(frame, 24 + body_length, true, WJ_WTBL_AP, wj_mgmt_seq);
}

/* an Ethernet frame to the network joined: EAPOL to the MCU, unprotected until the keys are in; the rest as data */
static bool
wj_tx_ethernet(const uint8_t *frame, uint32_t length)
{
	const bool eapol = length >= 14 && frame[12] == 0x88 && frame[13] == 0x8e;

	if (eapol && !wj_net.keyed) {
		return wj_tx_command_frame(frame, length, false, WJ_WTBL_AP, 0);       /* (as nicTxCmd's security frames) */
	}
	return wj_tx_msdu(frame, length, false, eapol, WJ_WTBL_AP, wj_net.keyed);
}

static void wj_eapol(const uint8_t *message, uint32_t length);

static void
wj_rx_ethernet(const uint8_t *frame, uint32_t length, bool protected)
{
	wj_rx_ethernets++;
	if (length < 14 || length > HAKIOS_NET_FRAME_MAX || !wj_net.joined || (wj_net.keyed && !protected)) {
		if (wj_net.keyed && !protected && length >= 14) {
			wj_st.clear++;
			if (wj_st.dropped_said++ < 6) {
				wj_log("connsys: dropped in the clear: to %s, type %02x%02x, %u bytes", (frame[0] & 1) ? "all" :
				    "us", frame[12], frame[13], length);
			}
		}
		return;                         /* (once the keys are in, nothing that came in the clear) */
	}
	if (frame[0] & 1) {
		wj_st.broadcast++;
	} else {
		wj_st.unicast++;
	}
	if (frame[12] == 0x08 && frame[13] == 0x06) {
		wj_st.arp++;
	} else if (frame[12] == 0x08 && frame[13] == 0x00 && length >= 34) {
		if (frame[23] == 6) {
			wj_st.tcp++;
		} else if (frame[23] == 17) {
			wj_st.udp++;
		} else {
			wj_st.other++;
		}
	} else {
		wj_st.other++;
	}
	if (frame[12] == 0x88 && frame[13] == 0x8e) {
		if (memcmp(frame + 6, wj_net.bssid, 6) == 0) {  /* (the handshake is the access point's) */
			wj_eapol(frame + 14, length - 14);
		}
	} else if (wj_net.linked) {
		hakios_net_input(frame, length);
	}
}

static unsigned wj_mgmt_heard;

static void
wj_rx_mgmt(const uint8_t *frame, uint32_t length)
{
	const uint8_t subtype = frame[0] >> 4;

	if (memcmp(frame + 10, wj_net.bssid, 6) != 0 || memcmp(frame + 4, w_mac, 6) != 0) {
		return;
	}
	wj_mgmt_heard++;
	if ((subtype == 12 || subtype == 10) && wj_net.joined) {       /* deauthentication, disassociation */
		wj_log("connsys: step 17 [%u ms]: the access point %s us (reason %u)", wj_ms(), subtype == 12 ?
		    "deauthenticated" : "disassociated", length >= 26 ? frame[24] | frame[25] << 8 : 0);
		wj_net.joined = wj_net.linked = wj_net.keyed = false;
		hakios_net_link_state(false);
		hakios_sta_lost(ECONNRESET);
		return;
	}
	if (wj_net.joined) {
		wj_st.last_mgmt[wj_st.mgmt++ % 4] = (uint8_t)(subtype | (subtype == 13 && length > 24 ? frame[24] << 4 : 0));
	}
	wj_mgmt.full = true;
	wj_mgmt.subtype = subtype;
	wj_mgmt.length = (uint16_t)(length < sizeof(wj_mgmt.frame) ? length : sizeof(wj_mgmt.frame));
	memcpy(wj_mgmt.frame, frame, wj_mgmt.length);
}

/* (wj_lock held) the next management frame of `subtype` from the access point, its length; 0 after `wait_ms` */
static uint32_t
wj_wait_mgmt(uint8_t subtype, unsigned wait_ms)
{
	for (unsigned t = 0; t <= wait_ms; t++) {
		(void)wj_pump(0xff, 0xff, NULL, 0);
		if (wj_mgmt.full && wj_mgmt.subtype == subtype) {
			wj_mgmt.full = false;
			return wj_mgmt.length;
		}
		lck_mtx_unlock(&w_lock);
		delay(1000);
		lck_mtx_lock(&w_lock);
	}
	return 0;
}

static bool
wj_add_key(bool pairwise, const uint8_t *key, unsigned length, unsigned index, uint8_t cipher, const uint8_t *rsc)
{
	uint8_t cmd[64] = { 0 };

	cmd[0] = 1;                             /* add */
	cmd[1] = pairwise ? 1 : 0;              /* the key frames are sent with */
	cmd[2] = pairwise ? 1 : 0;              /* unicast */
	memcpy(cmd + 4, wj_net.bssid, 6);
	cmd[10] = 0;                            /* BSS 0 */
	cmd[11] = cipher;
	cmd[12] = (uint8_t)index;
	cmd[13] = (uint8_t)length;
	cmd[14] = pairwise ? WJ_WTBL_AP : WJ_WTBL_BMC;
	memcpy(cmd + 16, key, length);
	if (rsc != NULL) {
		memcpy(cmd + 48, rsc, 8);
	}
	(void)wj_cmd(CMD_ID_ADD_REMOVE_KEY, true, cmd, sizeof(cmd));
	return wj_tx_ok;
}

/* (wj_lock held, from the pump) a message of WPA2's handshakes: answered, and its keys put in */
static void
wj_eapol(const uint8_t *message, uint32_t length)
{
	static uint8_t reply[14 + LX_WPA_REPLY_MOST];
	unsigned reply_length = 0;
	const char *why = NULL;
	int what;

	if (!wj_net.joined || !wj_net.secure) {
		return;
	}
	what = lx_wpa_message(&wj_net.wpa, message, length, reply + 14, &reply_length, &why);
	if (wj_net.eapol_said++ < 8) {
		wj_log("connsys: step 17 [%u ms]: EAPOL of %u bytes: %s%s", wj_ms(), length, what == LX_WPA_ANSWER ?
		    "message 1, answered" : what == LX_WPA_KEYS ? "message 3, answered; the keys go in" : what == LX_WPA_GROUP ?
		    "a new group key" : what == LX_WPA_NOTHING ? "not for us" : "REFUSED: ", what == LX_WPA_BAD && why != NULL ? why : "");
	}
	if (what <= 0) {
		return;
	}
	memcpy(reply, wj_net.bssid, 6);
	memcpy(reply + 6, w_mac, 6);
	reply[12] = 0x88;
	reply[13] = 0x8e;
	if (!wj_tx_ethernet(reply, 14 + reply_length) && wj_net.eapol_said <= 8) {
		wj_log("connsys: step 17: the answer was NOT TAKEN by the DMA");
	}
	/* a key already in is not put in again -- a message 3 or a group message sent once more would otherwise reset its
	 * packet numbers (the key reinstallation of "KRACK"); a retransmission is answered, and that is all */
	if (what == LX_WPA_KEYS && (!wj_net.keyed || memcmp(wj_net.pairwise_in, wj_net.wpa.pairwise, 16) != 0)) {
		(void)wj_add_key(true, wj_net.wpa.pairwise, 16, 0, 4 /* CIPHER_SUITE_CCMP */, NULL);
		memcpy(wj_net.pairwise_in, wj_net.wpa.pairwise, 16);
	}
	if ((what == LX_WPA_KEYS || what == LX_WPA_GROUP) && wj_net.wpa.group_length <= sizeof(wj_net.group_in) &&
	    (wj_net.group_in_length != wj_net.wpa.group_length || wj_net.group_in_index != wj_net.wpa.group_index ||
	    memcmp(wj_net.group_in, wj_net.wpa.group, wj_net.wpa.group_length) != 0)) {
		(void)wj_add_key(false, wj_net.wpa.group, wj_net.wpa.group_length, wj_net.wpa.group_index,
		    wj_net.wpa.group_length == 32 ? 2 /* TKIP */ : 4 /* CCMP */, wj_net.wpa.group_counter);
		memcpy(wj_net.group_in, wj_net.wpa.group, wj_net.wpa.group_length);
		wj_net.group_in_length = wj_net.wpa.group_length;
		wj_net.group_in_index = wj_net.wpa.group_index;
	}
	if (what == LX_WPA_KEYS) {
		wj_net.keyed = true;
	}
}

/* the rates of a beacon's elements (1 and 50) as gen4m's bit set (RATE_SET_BIT_*), and those that are basic */
static void
wj_rates(const struct hakios_sta_bss *bss, uint16_t *all, uint16_t *basic)
{
	static const uint8_t rate[14] = { 2, 4, 11, 22, 44, 66, 12, 18, 24, 36, 48, 72, 96, 108 };
	const uint8_t *ie = bss->elements, *end = bss->elements + bss->elements_length;

	*all = *basic = 0;
	for (; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1]) {
		if (ie[0] != 1 && ie[0] != 50) {
			continue;
		}
		for (unsigned i = 0; i < ie[1]; i++) {
			for (unsigned b = 0; b < 14; b++) {
				if ((ie[2 + i] & 0x7f) == rate[b]) {
					*all |= (uint16_t)(1u << b);
					*basic |= (ie[2 + i] & 0x80) ? (uint16_t)(1u << b) : 0;
				}
			}
		}
	}
}

/* an element of a beacon's, or NULL */
static const uint8_t *
wj_element(const struct hakios_sta_bss *bss, uint8_t id)
{
	const uint8_t *ie = bss->elements, *end = bss->elements + bss->elements_length;

	for (; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1]) {
		if (ie[0] == id) {
			return ie;
		}
	}
	return NULL;
}

static void
wj_bss_info(bool connected)
{
	uint8_t cmd[120] = { 0 };
	const bool five = wj_net.channel > 14;

	cmd[0] = 0;
	cmd[1] = connected ? 0 : 1;             /* MEDIA_STATE_CONNECTED / DISCONNECTED */
	cmd[2] = 0;                             /* OP_MODE_INFRASTRUCTURE */
	cmd[3] = wj_net.bss.ssid_length;
	memcpy(cmd + 4, wj_net.bss.ssid, wj_net.bss.ssid_length);
	memcpy(cmd + 36, wj_net.bssid, 6);
	memcpy(cmd + 44, &wj_net.operational, 2);
	memcpy(cmd + 46, &wj_net.basic, 2);
	cmd[48] = 0;                            /* the access point's STA record */
	{
		const uint16_t rate = wj_lowest_rate();

		memcpy(cmd + 50, &rate, 2);     /* u2HwDefaultFixedRateCode */
	}
	cmd[52] = five ? 3 : 1;                 /* PHY_TYPE_OFDM_INDEX / PHY_TYPE_ERP_INDEX */
	cmd[53] = wj_net.secure ? 7 : 0;        /* AUTH_MODE_WPA2_PSK / AUTH_MODE_OPEN */
	cmd[54] = wj_net.secure ? 6 : 1;        /* ENUM_ENCRYPTION3_ENABLED / ENUM_ENCRYPTION_DISABLED */
	cmd[55] = wj_net.phy;
	cmd[58] = WJ_WTBL_BMC;
	/* CMD_SET_BSS_RLM_PARAM at 68 */
	cmd[68] = 0;
	cmd[69] = five ? 2 : 1;                 /* BAND_5G / BAND_2G4 */
	cmd[70] = (uint8_t)wj_net.channel;
	cmd[81] = (wj_net.bss.capability & 0x20) ? 1 : 0;     /* short preamble */
	cmd[82] = (wj_net.bss.capability & 0x400) ? 1 : 0;    /* short slot */
	cmd[88] = 1;                            /* TX NSS */
	cmd[89] = 1;                            /* RX NSS */
	cmd[90] = 4;                            /* ENUM_BAND_AUTO */
	cmd[93] = 1;                            /* NSS */
	(void)wj_cmd(CMD_ID_SET_BSS_INFO, true, cmd, sizeof(cmd));
}

static void
wj_sta_record(uint8_t state)
{
	uint8_t cmd[200] = { 0 };
	const uint16_t listen = 10;

	cmd[0] = 0;
	cmd[1] = 0x41;                          /* STA_TYPE_LEGACY_AP */
	memcpy(cmd + 2, wj_net.bssid, 6);
	memcpy(cmd + 8, &wj_net.aid, 2);
	memcpy(cmd + 10, &listen, 2);
	cmd[12] = 0;
	cmd[13] = wj_net.phy;
	memcpy(cmd + 14, &wj_net.operational, 2);
	memcpy(cmd + 16, &wj_net.basic, 2);
	cmd[20] = state;                        /* STA_STATE_1 / STA_STATE_3 */
	cmd[23] = 1;                            /* CMD_UPDATE_STAREC_VER1 */
	cmd[50] = (uint8_t)((wj_net.bss.rssi + 110) * 2);     /* RCPI */
	cmd[54] = WJ_WTBL_AP;
	cmd[55] = WJ_WTBL_BMC;
	(void)wj_cmd(CMD_ID_UPDATE_STA_RECORD, true, cmd, sizeof(cmd));
}

static bool
wj_channel(bool take)
{
	static uint8_t token;
	uint8_t cmd[24] = { 0 }, granted[24];
	const uint32_t most = 4000;
	int got;

	if (take) {
		token = (uint8_t)(token + 1 != 0 ? token + 1 : 1);     /* a new one for each request (gen4m's ucTokenID) */
	}
	cmd[0] = 0;
	cmd[1] = token;
	cmd[2] = take ? 0 : 1;                  /* CMD_CH_ACTION_REQ / ABORT */
	cmd[3] = (uint8_t)wj_net.channel;
	cmd[5] = wj_net.channel > 14 ? 2 : 1;
	cmd[9] = 0;                             /* CH_REQ_TYPE_JOIN */
	cmd[10] = 4;                            /* ENUM_BAND_AUTO */
	memcpy(cmd + 12, &most, 4);
	(void)wj_cmd(CMD_ID_CH_PRIVILEGE, true, cmd, sizeof(cmd));
	if (!take || !wj_tx_ok) {
		return wj_tx_ok;
	}
	got = wj_wait(EVENT_ID_CH_PRIVILEGE, 0, granted, sizeof(granted), 2000);
	return got >= 3 && granted[2] == 0;     /* EVENT_CH_STATUS_GRANT */
}

/* the RSN element of ours, as the association request carries it: WPA2, CCMP, PSK; the group cipher the network's */
static unsigned
wj_rsn(uint8_t *rsn, uint8_t group)
{
	static const uint8_t ours[22] = { 48, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac,
		                         2, 0, 0 };

	memcpy(rsn, ours, sizeof(ours));
	rsn[7] = group;
	return sizeof(ours);
}

static int
wj_join(const struct hakios_sta_join *what)
{
	static uint8_t body[320];
	const uint32_t began = wj_ms();
	const struct hakios_sta_bss *best = NULL;
	const uint8_t *rsn_ie, *tim;
	uint32_t got = 0, at;
	uint16_t status = 0xffff, capability;
	bool zero_bssid = (what->bssid[0] | what->bssid[1] | what->bssid[2] | what->bssid[3] | what->bssid[4] | what->bssid[5]) == 0;

	for (unsigned pass = 0; pass < 2 && best == NULL; pass++) {
		if (pass == 1) {
			w_scan_once("scan-join-retry");
			w_publish();
		}
		for (unsigned i = 0; i < w_pub_n; i++) {
			const struct hakios_sta_bss *b = &w_pub[i];

			if (b->ssid_length == what->ssid_length && memcmp(b->ssid, what->ssid, b->ssid_length) == 0 &&
			    (zero_bssid || memcmp(b->bssid, what->bssid, 6) == 0) && (best == NULL || b->rssi > best->rssi)) {
				best = b;
			}
		}
	}
	if (best == NULL) {
		wj_log("connsys: step 17: the network asked for is not heard");
		return ENOENT;
	}
	bzero(&wj_net, sizeof(wj_net));
	wj_net.bss = *best;
	memcpy(wj_net.bssid, best->bssid, 6);
	wj_net.channel = best->frequency == 2484 ? 14 : best->frequency < 5000 ? (best->frequency - 2407u) / 5 :
	    (best->frequency - 5000u) / 5;
	wj_rates(best, &wj_net.operational, &wj_net.basic);
	wj_net.phy = wj_net.channel > 14 ? (1u << 3) : (wj_net.operational & 0x3f00) ? 0x3 : 0x1;
	rsn_ie = wj_element(best, 48);
	wj_net.secure = what->security == HAKIOS_STA_WPA2_PSK;
	if (wj_net.secure != (rsn_ie != NULL)) {
		wj_log("connsys: step 17: the network is %s, and %s was asked for", rsn_ie != NULL ? "WPA2" : "open",
		    wj_net.secure ? "WPA2" : "an open one");
		return EPROTONOSUPPORT;
	}
	if (wj_net.secure) {
		wj_net.group_cipher = rsn_ie[1] >= 6 ? rsn_ie[7] : 4;
		wj_net.rsn_length = wj_rsn(wj_net.rsn, wj_net.group_cipher);
		if (what->passphrase_length != 0) {
			lx_wpa_pmk(what->passphrase, what->passphrase_length, best->ssid, best->ssid_length, wj_net.wpa.pmk);
		} else {
			memcpy(wj_net.wpa.pmk, what->pmk, 32);
		}
		memcpy(wj_net.wpa.own, w_mac, 6);
		memcpy(wj_net.wpa.peer, wj_net.bssid, 6);
		read_random(wj_net.wpa.own_nonce, sizeof(wj_net.wpa.own_nonce));
		wj_net.wpa.rsn = wj_net.rsn;
		wj_net.wpa.rsn_length = wj_net.rsn_length;
	}
	wj_log("connsys: step 17 [%u ms]: joining %02x:%02x:%02x:..:%02x on channel %u (%d dBm, %s, rates %#x basic %#x)",
	    wj_ms(), wj_net.bssid[0], wj_net.bssid[1], wj_net.bssid[2], wj_net.bssid[5], wj_net.channel, best->rssi, wj_net.secure ?
	    "WPA2" : "open", wj_net.operational, wj_net.basic);

	(void)wj_bss_active(true);
	if (!wj_channel(true)) {
		wj_log("connsys: step 17: the channel was NOT GRANTED");
		(void)wj_bss_active(false);
		return EIO;
	}
	wj_bss_info(false);
	wj_sta_record(0);                       /* STA_STATE_1 */
	wj_mgmt.full = false;

	/* Authentication, open system: algorithm 0, sequence 1, status 0 -- answered with sequence 2 */
	wj_mgmt_heard = 0;
	unsigned sent = 0;
	for (unsigned try = 0; try < 3 && status != 0; try++) {
		const uint8_t auth[6] = { 0, 0, 1, 0, 0, 0 };

		sent += wj_tx_mgmt(11, auth, sizeof(auth)) ? 1 : 0;
		if ((got = wj_wait_mgmt(11, 300)) >= 30 && wj_mgmt.frame[26] == 2) {
			status = (uint16_t)(wj_mgmt.frame[28] | wj_mgmt.frame[29] << 8);
		}
	}
	wj_log("connsys: step 17 [%u ms]: authentication %s (status %u; %u of the frames taken by the DMA, %u "
	    "addressed to us from it, %u frames in all)", wj_ms(), status == 0 ? "accepted" : got == 0 ? "NOT ANSWERED" : "REFUSED",
	    status, sent, wj_mgmt_heard, w_frames);
	if (status != 0) {
		goto failed;
	}

	/* Association Request: capability, listen interval, the name, the rates, ours RSN */
	capability = (uint16_t)((best->capability & 0x0421) | 0x0001 | (wj_net.secure ? 0x0010 : 0));
	at = 0;
	memcpy(body + at, &capability, 2);
	body[at + 2] = 10;
	body[at + 3] = 0;
	at += 4;
	body[at++] = 0;
	body[at++] = best->ssid_length;
	memcpy(body + at, best->ssid, best->ssid_length);
	at += best->ssid_length;
	for (uint8_t id = 1; id <= 50; id += 49) {      /* supported rates (1), extended rates (50), as the network has them */
		const uint8_t *ie = wj_element(best, id);

		if (ie != NULL && at + 2 + ie[1] <= sizeof(body) - 32) {
			memcpy(body + at, ie, 2 + ie[1]);
			at += 2 + ie[1];
		}
	}
	if (wj_net.secure) {
		memcpy(body + at, wj_net.rsn, wj_net.rsn_length);
		at += wj_net.rsn_length;
	}
	status = 0xffff;
	for (unsigned try = 0; try < 3 && status != 0; try++) {
		(void)wj_tx_mgmt(0, body, at);
		if ((got = wj_wait_mgmt(1, 500)) >= 30) {
			status = (uint16_t)(wj_mgmt.frame[26] | wj_mgmt.frame[27] << 8);
			wj_net.aid = (uint16_t)((wj_mgmt.frame[28] | wj_mgmt.frame[29] << 8) & 0x3fff);
		}
	}
	wj_log("connsys: step 17 [%u ms]: association %s (status %u, AID %u)", wj_ms(), status == 0 ? "accepted" :
	    got == 0 ? "NOT ANSWERED" : "REFUSED", status, wj_net.aid);
	if (status != 0) {
		goto failed;
	}

	/* joined: the access point's record in state 3, the network connected, the power manager told */
	wj_sta_record(2);                       /* STA_STATE_3 */
	wj_bss_info(true);
	{
		uint8_t pm[12] = { 0 };

		tim = wj_element(best, 5);
		pm[0] = 0;
		pm[1] = tim != NULL && tim[1] >= 2 ? tim[3] : 1;
		memcpy(pm + 2, &wj_net.aid, 2);
		memcpy(pm + 4, &best->beacon_interval, 2);
		(void)wj_cmd(CMD_ID_INDICATE_PM_BSS_CONNECTED, true, pm, sizeof(pm));
	}
	(void)wj_channel(false);
	{
		/* CMD_ID_POWER_SAVE_MODE, CMD_PS_PROFILE: constantly awake (Param_PowerModeCAM) -- run 458: 80 s after the join
		 * the unicast frames stopped and the broadcasts went on, as for a station the access point thinks asleep */
		const uint8_t cam[4] = { 0, 0, 0, 0 };

		(void)wj_cmd(0x05, true, cam, sizeof(cam));
	}
	wj_net.joined = true;
	if (wj_net.secure) {
		for (unsigned t = 0; t < 8000 && !wj_net.keyed && wj_net.joined; t += 10) {
			(void)wj_pump(0xff, 0xff, NULL, 0);
			lck_mtx_unlock(&w_lock);
			delay(10000);
			lck_mtx_lock(&w_lock);
		}
		if (!wj_net.keyed) {
			wj_log("connsys: step 17 [%u ms]: WPA2's handshake did NOT come through (%u messages; %u Ethernet "
			    "frames, %u dropped, %u frames in all)", wj_ms(), wj_net.eapol_said, wj_rx_ethernets, wj_rx_dropped, w_frames);
			wj_net.joined = false;
			goto failed;
		}
	}
	wj_net.linked = true;
	hakios_net_link_state(true);
	wj_log("connsys: step 17 [%u ms]: THE NETWORK IS JOINED%s, %u ms in all", wj_ms(), wj_net.secure ?
	    " AND ITS KEYS ARE IN" : "", wj_ms() - began);
	return 0;

failed:
	(void)wj_channel(false);
	{
		const uint8_t remove[4] = { 0, 0, 0, 0 };     /* STA_REC_CMD_ACTION_STA, record 0, BSS 0 */

		(void)wj_cmd(CMD_ID_REMOVE_STA_RECORD, true, remove, sizeof(remove));
	}
	(void)wj_bss_active(false);
	return wj_net.secure && wj_net.eapol_said != 0 ? EAUTH : ETIMEDOUT;
}

static void
wj_leave(void)
{
	const uint8_t reason[2] = { 3, 0 };     /* leaving */
	const uint8_t remove[4] = { 0, 0, 0, 0 };

	if (!wj_net.joined) {
		return;
	}
	(void)wj_tx_mgmt(12, reason, sizeof(reason));
	wj_net.joined = wj_net.linked = wj_net.keyed = false;
	hakios_net_link_state(false);
	(void)wj_cmd(CMD_ID_REMOVE_STA_RECORD, true, remove, sizeof(remove));
	wj_bss_info(false);
	(void)wj_bss_active(false);
}


/* Called by the common RXD v2 parser, with w_lock held. */
static void
wj_receive(const uint8_t *f, uint32_t len, uint32_t dw1, uint32_t dw2)
{
    if (len < 14 || (dw1 & 0x0f800000u)) return;
    unsigned wlan = dw1 & 0x3ff;
    bool protected = ((dw1 >> 16) & 31) != 0;
    if (dw2 & (1u << 13)) {
        if (wlan == WJ_WTBL_AP || (wlan == WJ_WTBL_BMC && (f[0] & 1))) wj_rx_ethernet(f, len, protected);
        return;
    }
    if (len < 24) return;
    if ((f[0] & 0x0c) == 0) { wj_rx_mgmt(f, len); return; }
    unsigned hdr = 24 + ((f[0] & 0x80) ? 2 : 0);
    if ((f[0] & 0x0c) != 8 || (f[1] & 3) != 2 || len < hdr + 8 ||
        memcmp(f + 10, wj_net.bssid, 6) || memcmp(f + hdr, "\xaa\xaa\x03\x00\x00\x00", 6)) return;
    uint8_t ether[HAKIOS_NET_FRAME_MAX];
    unsigned n = len - hdr - 8 + 14;
    if (n > sizeof(ether)) return;
    memcpy(ether, f + 4, 6); memcpy(ether + 6, f + 16, 6);
    memcpy(ether + 12, f + hdr + 6, n - 12);
    wj_rx_ethernet(ether, n, protected);
}
