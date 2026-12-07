/* Real shared debounce/entry predicates, not a fake MMIO or XNU test. */
#include <assert.h>
#include <stdio.h>
#include "../drivers/input/tb375fc_key.h"
int main(void) {
    struct tb_key_filter s={0}; struct tb_key_event e={0};
    assert(!tb_key_sample(&s,0xffff,0,&e));
    assert(!tb_key_sample(&s,0xfffe,10,&e));
    assert(!tb_key_sample(&s,0xffff,15,&e));
    assert(!tb_key_sample(&s,0xfffe,20,&e));
    assert(!tb_key_sample(&s,0xfffe,39,&e));
    assert(tb_key_sample(&s,0xfffe,40,&e) && e.down==1 && e.sequence==1);
    assert(e.version==1 && e.page==0xc && e.usage==0xea && e.raw==0xfffe);
    assert(!tb_key_sample(&s,0xfffe,90,&e)); /* hold has no repeats */
    assert(!tb_key_sample(&s,0xffff,100,&e));
    assert(!tb_key_sample(&s,0xfffe,105,&e));
    assert(!tb_key_sample(&s,0xffff,110,&e));
    assert(tb_key_sample(&s,0xffff,130,&e) && e.down==0 && e.sequence==2);
    assert(!tb_key_sample(&s,0xfffd,160,&e)); /* other bit is not our key */
    assert(tb_key_entry(1,0xffff,0,0,0,2u<<20));
    assert(!tb_key_entry(0,0xffff,0,0,0,2u<<20));
    assert(!tb_key_entry(1,0xfffe,0,0,0,2u<<20));
    assert(!tb_key_entry(1,0xffff,TB_KEY_IRQ_BIT,0,0,2u<<20));
    assert(!tb_key_entry(1,0xffff,0,TB_KEY_IRQ_BIT,0,2u<<20));
    assert(!tb_key_entry(1,0xffff,0,0,TB_KEY_IRQ_BIT,2u<<20));
    assert(tb_key_entry(1,0xffff,0,0,0,0)); /* level at LK handoff is fine */
    assert(tb_key_irq_idle(~TB_KEY_IRQ_BIT,~TB_KEY_IRQ_BIT)); /* only bit170 */
    puts("M2b shared policy: debounce bounce hold release ABI entry negatives passed");
}
