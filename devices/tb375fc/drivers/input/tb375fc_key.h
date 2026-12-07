/* TB375FC single-key ABI/policy. No hardware access in this file. */
#ifndef TB375FC_KEY_H
#define TB375FC_KEY_H
#ifndef KERNEL
#include <stdint.h>
#endif
#define TB_KEY_PHYS 0x1c00e000u
#define TB_KEY_INTID 170u
#define TB_KEY_IRQ_BIT (1u << 10)
#define TB_KEY_DEBOUNCE_MS 20u
struct tb_key_event { uint32_t version, sequence, page, usage, down, raw; };
struct tb_key_filter {
    uint64_t since;
    uint32_t seen, stable, sequence;
};
static inline int tb_key_sample(struct tb_key_filter *s, uint16_t raw,
                                uint64_t ms, struct tb_key_event *e) {
    uint32_t down = !(raw & 1);
    if (down != s->seen) { s->seen=down; s->since=ms; }
    if (down == s->stable || ms-s->since < TB_KEY_DEBOUNCE_MS) return 0;
    s->stable=down;
    *e=(struct tb_key_event){1,++s->sequence,0x0c,0xea,down,raw};
    return 1;
}
static inline int tb_key_irq_idle(uint32_t enable, uint32_t active) {
    return !((enable|active)&TB_KEY_IRQ_BIT);
}
/* The driver polls; SPI170's trigger mode is whatever LK left (level at the LK handoff,
 * edge only once Android configured it: devloop 20261107T132257Z). Entry does not judge
 * it; key_ro_restore() requires it unchanged instead. */
static inline int tb_key_entry(uint16_t en, uint16_t mem,
                               uint32_t enable, uint32_t active,
                               uint32_t pending, uint32_t cfg) {
    (void)cfg;
    return en==1 && (mem&1) && tb_key_irq_idle(enable,active) &&
        !(pending&TB_KEY_IRQ_BIT);
}
#endif
