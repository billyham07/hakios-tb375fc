/*
 * TB375FC: per-thread CPU accounting for the USB live log (tbcpuacct=, default 1 on this diagnostic candidate).
 * A kernel thread walks every task every tbcpuacct_period seconds (default 15), starting at tbcpuacct_at
 * (default 30 s). Each dump prints the top threads by CPU-time delta (user+system), the P/E-cluster split
 * from Recount, the CPU they last ran on, and a 5 ms statistical sample of who was on each CPU (especially cpu7).
 * tbcpuacct=0 disables it. Stopped from tb375fc_prepare_return like the other workers.
 */
#ifndef _TB375FC_CPUACCT_H_
#define _TB375FC_CPUACCT_H_

extern volatile int acct_worker;
extern volatile uint32_t tbcpuacct_ms;
extern void tbcpuacct_start(void);
extern void tbcpuacct_stop(void);
/* cumulative idle time (mach units) of cpu 0..n-1 from Recount; returns how many were filled */
extern int tbcpu_idle_mach(uint64_t *idle, int n);

#endif /* _TB375FC_CPUACCT_H_ */
