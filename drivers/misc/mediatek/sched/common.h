/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2021 MediaTek Inc.
 */
#ifndef _SCHED_COMMON_H
#define _SCHED_COMMON_H

/* per-entity util_est lives in kernel/sched/sched.h before 6.6 */
#ifndef _KERNEL_SCHED_SCHED_H
struct util_est {
	unsigned int enqueued;
	unsigned int ewma;
};
#endif

/*
 * 6.6 keeps this enum in kernel/sched/sched.h under the name cpu_util_type.
 * Vendor callers still say schedutil_type, so alias it when that header is in
 * scope and only define a local copy when it is not.
 */
#ifdef _KERNEL_SCHED_SCHED_H
#define schedutil_type	cpu_util_type
#else
enum schedutil_type {
	FREQUENCY_UTIL,
	ENERGY_UTIL,
};
#endif

#if IS_ENABLED(CONFIG_NONLINEAR_FREQ_CTL)
extern void mtk_map_util_freq(void *data, unsigned long util, unsigned long freq,
			struct cpumask *cpumask, unsigned long *next_freq);
#else
#define mtk_map_util_freq(data, util, freq, cap, next_freq)
#endif /* CONFIG_NONLINEAR_FREQ_CTL */

#if IS_ENABLED(CONFIG_MTK_CPUFREQ_SUGOV_EXT)
DECLARE_PER_CPU(int, cpufreq_idle_cpu);
DECLARE_PER_CPU(spinlock_t, cpufreq_idle_cpu_lock);
unsigned long mtk_cpu_util(int cpu, unsigned long util_cfs,
				unsigned long max, enum schedutil_type type,
				struct task_struct *p);
int dequeue_idle_cpu(int cpu);
#endif
__always_inline
unsigned long mtk_uclamp_rq_util_with(struct rq *rq, unsigned long util,
				  struct task_struct *p);


/* --- 6.6 compat: helpers that lived in kernel/sched/sched.h on 5.10 --- */
static inline unsigned int group_first_cpu(struct sched_group *group)
{
	return cpumask_first(sched_group_span(group));
}

static inline int task_running(struct rq *rq, struct task_struct *p)
{
	return rq->curr == p;
}

static inline bool task_may_not_preempt(struct task_struct *task, int cpu)
{
	return false;
}

#ifdef CONFIG_UCLAMP_TASK_GROUP
static inline bool uclamp_latency_sensitive(struct task_struct *p)
{
	struct cgroup_subsys_state *css = task_css(p, cpu_cgrp_id);
	struct task_group *tg;

	if (!css)
		return false;
	tg = container_of(css, struct task_group, css);

	return tg->latency_sensitive;
}
#else
static inline bool uclamp_latency_sensitive(struct task_struct *p)
{
	return false;
}
#endif
/* --- end 6.6 compat --- */

#endif /* _SCHED_COMMON_H */
