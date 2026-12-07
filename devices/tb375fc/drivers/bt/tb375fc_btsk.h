/* TB375FC Skywalk kernel pipe (NEXUS_TYPE_KERNEL_PIPE) for iPadOS 16.5 bluetoothd H4BC transport.
 *
 * Ported from work/references/hakios-xnu-mtk-new origin/mtk:xnu/files/bsd/dev/redwood_btsk.c.
 * Included from tb375fc_bt.h (inside hakios.tb375fc_wdt.c).
 */
#include <sys/random.h>
#include <skywalk/os_skywalk_private.h>

static void tbbt_sk_tx_enqueue(const uint8_t *bytes, unsigned length);

static LCK_GRP_DECLARE(tbbt_sk_grp, "tb375fc-btsk");
static LCK_MTX_DECLARE(tbbt_sk_lock, &tbbt_sk_grp);

#define TBBT_SK_RXQ     32768u
static uint8_t tbbt_sk_rxq[TBBT_SK_RXQ];
static unsigned tbbt_sk_rxq_head, tbbt_sk_rxq_count;
static uint32_t tbbt_sk_rx_dropped;

static nexus_controller_t tbbt_sk_ncd;
static uuid_t tbbt_sk_dom_uuid, tbbt_sk_prov_uuid, tbbt_sk_nx_uuid;
static bool tbbt_sk_ready;
static volatile int tbbt_sk_connected;
static uintptr_t tbbt_sk_nx_ctx;
static kern_channel_ring_t tbbt_sk_txring, tbbt_sk_rxring;
static kern_pbufpool_t tbbt_sk_tx_pp, tbbt_sk_rx_pp;

static errno_t tbbt_sk_dom_init(__unused kern_nexus_domain_provider_t dp) { return 0; }
static void tbbt_sk_dom_fini(__unused kern_nexus_domain_provider_t dp) {}

static errno_t
tbbt_sk_pre_connect(__unused kern_nexus_provider_t nxprov, proc_t p, kern_nexus_t nexus,
                    nexus_port_t port, kern_channel_t channel, void **ch_ctx)
{
    errno_t err = kern_nexus_get_pbufpool(nexus, &tbbt_sk_tx_pp, &tbbt_sk_rx_pp);
    *ch_ctx = channel;
    printf("tb375fc-bt: skywalk pre_connect pid=%d port=%u pp=%p/%p err=%d\n",
        proc_pid(p), port, tbbt_sk_tx_pp, tbbt_sk_rx_pp, err);
    return 0;
}

static errno_t
tbbt_sk_connected_cb(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                     __unused kern_channel_t channel)
{
    lck_mtx_lock(&tbbt_sk_lock);
    tbbt_sk_rxq_head = tbbt_sk_rxq_count = 0;
    tbbt_sk_connected = 1;
    lck_mtx_unlock(&tbbt_sk_lock);
    printf("tb375fc-bt: skywalk channel connected\n");
    return 0;
}

static void
tbbt_sk_pre_disconnect(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                       __unused kern_channel_t channel)
{
    lck_mtx_lock(&tbbt_sk_lock);
    tbbt_sk_connected = 0;
    lck_mtx_unlock(&tbbt_sk_lock);
    printf("tb375fc-bt: skywalk pre_disconnect\n");
}

static void
tbbt_sk_disconnected_cb(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                        __unused kern_channel_t channel)
{
    printf("tb375fc-bt: skywalk disconnected\n");
}

static errno_t
tbbt_sk_ring_init(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                  __unused kern_channel_t channel, kern_channel_ring_t ring,
                  boolean_t is_tx_ring, void **ring_ctx)
{
    lck_mtx_lock(&tbbt_sk_lock);
    if (is_tx_ring) tbbt_sk_txring = ring;
    else tbbt_sk_rxring = ring;
    lck_mtx_unlock(&tbbt_sk_lock);
    *ring_ctx = ring;
    return 0;
}

static void
tbbt_sk_ring_fini(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                  kern_channel_ring_t ring)
{
    lck_mtx_lock(&tbbt_sk_lock);
    if (ring == tbbt_sk_txring) tbbt_sk_txring = NULL;
    else if (ring == tbbt_sk_rxring) tbbt_sk_rxring = NULL;
    lck_mtx_unlock(&tbbt_sk_lock);
}

static errno_t
tbbt_sk_slot_init(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                  __unused kern_channel_ring_t ring, channel_slot_t slot,
                  __unused uint32_t slot_id, struct kern_slot_prop **slot_prop_addr, void **pslot_ctx)
{
    *slot_prop_addr = NULL;
    *pslot_ctx = slot;
    return 0;
}

static void
tbbt_sk_slot_fini(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                  __unused kern_channel_ring_t ring, __unused channel_slot_t slot,
                  __unused uint32_t slot_id)
{}

/* User TX ring -> bridge TX queue (whole H4 packets) */
static errno_t
tbbt_sk_sync_tx(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                kern_channel_ring_t ring, __unused uint32_t flags)
{
    kern_channel_slot_t slot = kern_channel_get_next_slot(ring, NULL, NULL), last = NULL;
    while (slot != NULL) {
        kern_packet_t ph = kern_channel_slot_get_packet(ring, slot);
        if (ph != 0) {
            kern_buflet_t buf = kern_packet_get_next_buflet(ph, NULL);
            if (buf != NULL) {
                uint8_t *base = (uint8_t *)kern_buflet_get_data_address(buf);
                uint16_t length = kern_buflet_get_data_length(buf);
                uint16_t offset = kern_buflet_get_data_offset(buf);
                if (base != NULL && length > 0)
                    tbbt_sk_tx_enqueue(base + offset, length);
            }
            (void)kern_channel_slot_detach_packet(ring, slot, ph);
            if (tbbt_sk_tx_pp != NULL)
                kern_pbufpool_free(tbbt_sk_tx_pp, ph);
        }
        last = slot;
        slot = kern_channel_get_next_slot(ring, slot, NULL);
    }
    if (last != NULL) kern_channel_advance_slot(ring, last);
    (void)kern_channel_reclaim(ring);
    return 0;
}

/* Bridge RX queue -> user RX ring */
static errno_t
tbbt_sk_sync_rx(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus,
                kern_channel_ring_t ring, __unused uint32_t flags)
{
    kern_channel_slot_t slot, last = NULL;
    (void)kern_channel_reclaim(ring);
    slot = kern_channel_get_next_slot(ring, NULL, NULL);
    lck_mtx_lock(&tbbt_sk_lock);
    while (slot != NULL && tbbt_sk_rxq_count > 0 && tbbt_sk_rx_pp != NULL) {
        kern_packet_t ph = 0;
        if (kern_pbufpool_alloc_nosleep(tbbt_sk_rx_pp, 1, &ph) != 0 || ph == 0) break;
        kern_buflet_t buf = kern_packet_get_next_buflet(ph, NULL);
        uint8_t *base = buf != NULL ? (uint8_t *)kern_buflet_get_data_address(buf) : NULL;
        unsigned room = buf != NULL ? kern_buflet_get_data_limit(buf) : 0;
        if (base == NULL || room == 0) {
            kern_pbufpool_free(tbbt_sk_rx_pp, ph);
            break;
        }
        unsigned n = tbbt_sk_rxq_count;
        if (n > room) n = room;
        for (unsigned i = 0; i < n; i++)
            base[i] = tbbt_sk_rxq[(tbbt_sk_rxq_head + i) % TBBT_SK_RXQ];
        tbbt_sk_rxq_head = (tbbt_sk_rxq_head + n) % TBBT_SK_RXQ;
        tbbt_sk_rxq_count -= n;
        (void)kern_buflet_set_data_offset(buf, 0);
        (void)kern_buflet_set_data_length(buf, (uint16_t)n);
        (void)kern_packet_finalize(ph);
        if (kern_channel_slot_attach_packet(ring, slot, ph) != 0) {
            kern_pbufpool_free(tbbt_sk_rx_pp, ph);
            break;
        }
        last = slot;
        slot = kern_channel_get_next_slot(ring, slot, NULL);
    }
    lck_mtx_unlock(&tbbt_sk_lock);
    if (last != NULL) kern_channel_advance_slot(ring, last);
    return 0;
}

static void
tbbt_btsk_deliver(const uint8_t *bytes, unsigned length)
{
    kern_channel_ring_t ring;
    lck_mtx_lock(&tbbt_sk_lock);
    if (!tbbt_sk_ready || !tbbt_sk_connected) {
        lck_mtx_unlock(&tbbt_sk_lock);
        return;
    }
    if (length > TBBT_SK_RXQ - tbbt_sk_rxq_count) {
        tbbt_sk_rx_dropped += length;
        lck_mtx_unlock(&tbbt_sk_lock);
        return;
    }
    for (unsigned i = 0; i < length; i++) {
        tbbt_sk_rxq[(tbbt_sk_rxq_head + tbbt_sk_rxq_count) % TBBT_SK_RXQ] = bytes[i];
        tbbt_sk_rxq_count++;
    }
    ring = tbbt_sk_rxring;
    lck_mtx_unlock(&tbbt_sk_lock);
    if (ring != NULL) (void)kern_channel_notify(ring, 0);
}

static void
tbbt_btsk_reset_rx(void)
{
    lck_mtx_lock(&tbbt_sk_lock);
    tbbt_sk_rxq_head = tbbt_sk_rxq_count = 0;
    lck_mtx_unlock(&tbbt_sk_lock);
}

static bool
tbbt_btsk_uuid(uuid_t out)
{
    if (!tbbt_sk_ready) return false;
    uuid_copy(out, tbbt_sk_nx_uuid);
    return true;
}

static bool
tbbt_btsk_init(void)
{
    if (tbbt_sk_ready) return true;
    nexus_attr_t nxa = NULL;
    errno_t err;
    struct kern_nexus_domain_provider_init dom_init = {
        .nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
        .nxdpi_flags = 0,
        .nxdpi_init = tbbt_sk_dom_init,
        .nxdpi_fini = tbbt_sk_dom_fini,
    };
    struct kern_nexus_provider_init prov_init = {
        .nxpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
        .nxpi_flags = NXPIF_VIRTUAL_DEVICE,
        .nxpi_pre_connect = tbbt_sk_pre_connect,
        .nxpi_connected = tbbt_sk_connected_cb,
        .nxpi_pre_disconnect = tbbt_sk_pre_disconnect,
        .nxpi_disconnected = tbbt_sk_disconnected_cb,
        .nxpi_ring_init = tbbt_sk_ring_init,
        .nxpi_ring_fini = tbbt_sk_ring_fini,
        .nxpi_slot_init = tbbt_sk_slot_init,
        .nxpi_slot_fini = tbbt_sk_slot_fini,
        .nxpi_sync_tx = tbbt_sk_sync_tx,
        .nxpi_sync_rx = tbbt_sk_sync_rx,
        .nxpi_tx_doorbell = NULL,
    };
    struct kern_nexus_init nx_init = {
        .nxi_version = KERN_NEXUS_CURRENT_VERSION,
        .nxi_flags = 0,
        .nxi_tx_pbufpool = NULL,
        .nxi_rx_pbufpool = NULL,
    };

    read_random(&tbbt_sk_nx_ctx, sizeof(tbbt_sk_nx_ctx));
    err = kern_nexus_register_domain_provider(NEXUS_TYPE_KERNEL_PIPE, (const uint8_t *)"tb375fc_bt",
        &dom_init, sizeof(dom_init), &tbbt_sk_dom_uuid);
    if (err) { printf("tb375fc-bt: skywalk dom err=%d\n", err); return false; }
    err = kern_nexus_controller_create(&tbbt_sk_ncd);
    if (err) { printf("tb375fc-bt: skywalk ctrl err=%d\n", err); return false; }
    err = kern_nexus_attr_create(&nxa);
    if (err) { printf("tb375fc-bt: skywalk attr err=%d\n", err); return false; }
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_ANONYMOUS, 1);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_TX_RINGS, 1);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_RX_RINGS, 1);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_TX_SLOTS, 64);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_RX_SLOTS, 64);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_SLOT_BUF_SIZE, 2048);
    err = kern_nexus_controller_register_provider(tbbt_sk_ncd, tbbt_sk_dom_uuid,
        (const uint8_t *)"com.apple.nexus.tb375fc_bt", &prov_init, sizeof(prov_init), nxa, &tbbt_sk_prov_uuid);
    kern_nexus_attr_destroy(nxa);
    if (err) { printf("tb375fc-bt: skywalk prov err=%d\n", err); return false; }
    err = kern_nexus_controller_alloc_provider_instance(tbbt_sk_ncd, tbbt_sk_prov_uuid,
        (const void *)tbbt_sk_nx_ctx, NULL, &tbbt_sk_nx_uuid, &nx_init);
    if (err) { printf("tb375fc-bt: skywalk inst err=%d\n", err); return false; }
    lck_mtx_lock(&tbbt_sk_lock);
    tbbt_sk_ready = true;
    lck_mtx_unlock(&tbbt_sk_lock);
    uuid_string_t txt;
    uuid_unparse_upper(tbbt_sk_nx_uuid, txt);
    printf("tb375fc-bt: skywalk kernel pipe %s ready\n", txt);
    return true;
}
