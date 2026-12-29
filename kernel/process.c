#include "proc.h"
#include "security.h"
#include "../gui/terminal.h"
#include "ipc.h"
#include "service.h"
#include "vga.h"
#include "klog.h"
#include "pit.h"
#include "debug.h"
#include "gdt.h"
#include "memory.h"
#include "pmd.h"
#include "../gui/window.h"


#include <stddef.h>
#include <stdint.h>

extern void context_switch(struct context *old_ctx, struct context *new_ctx);

#if CONFIG_SCHED_PRIORITY_LEVELS < 1
#error "CONFIG_SCHED_PRIORITY_LEVELS must be at least 1"
#endif

#if CONFIG_SCHED_PRIORITY_LEVELS > 32
#error "CONFIG_SCHED_PRIORITY_LEVELS must not exceed 32"
#endif

#define SCHED_PRIORITY_LEVELS CONFIG_SCHED_PRIORITY_LEVELS
#define SCHED_PRIORITY_MIN    CONFIG_SCHED_MIN_PRIORITY
#define SCHED_PRIORITY_MAX    (CONFIG_SCHED_PRIORITY_LEVELS - 1)

struct run_queue
{
	struct process *head;
	struct process *tail;
};

static struct process processes[MAX_PROCS];
static struct run_queue ready_queues[SCHED_PRIORITY_LEVELS];
static uint32_t ready_bitmap = 0;
static struct context scheduler_ctx;
static struct process *current_process = NULL;
static struct process *idle_process = NULL;
static struct process *sleep_list = NULL;
static int next_pid = 1;
static int scheduler_active = 0;
/* 1 only while a thread actually owns the CPU. The scheduler loop runs
 * on the boot stack while thread contexts point into processes[].stack,
 * so timer-driven preemption must never fire against the scheduler's own
 * execution path: doing so saved the boot-stack esp into a thread's ctx
 * and double-resumed the scheduler loop, corrupting frames (#UD with a
 * garbage EIP). */
static int thread_cpu_owned = 0;
static int scheduler_channel_id = -1;

enum scheduler_event_type
{
	SCHED_EVENT_CREATE = 1,
	SCHED_EVENT_EXIT = 2,
	SCHED_EVENT_RECLAIM = 3
};

struct scheduler_event
{
	uint8_t action;
	uint8_t state;
	uint16_t reserved;
	int32_t pid;
	int32_t value;
};

static int int_to_string(int value, char *out);
static void log_process_event(const char *prefix, int pid);
static void zero_memory(void *ptr, size_t size);
static void scheduler_send_event(uint8_t action, int pid, int value, proc_state_t state);
static struct process *alloc_process_slot(void);
static uint32_t *stack_align(uint32_t *ptr);
static void thread_bootstrap(void) __attribute__((noreturn, naked));
static void thread_entry_trampoline(void) __attribute__((used));
static int acquire_pid(void);
static uint8_t scheduler_clamp_priority(int value);
static uint32_t scheduler_timeslice_for(uint8_t priority);
static void scheduler_reset_priority(struct process *proc_exec);
static void scheduler_demote_priority(struct process *proc_exec);
static void scheduler_boost_priority(struct process *proc_exec);
static void scheduler_arm_timeslice(struct process *proc_exec);
static void scheduler_enqueue_ready(struct process *proc_exec);
static struct process *scheduler_dequeue_next(void);
static void scheduler_remove_from_ready(struct process *proc_exec);
static struct process *scheduler_pick_deadline(void);
static struct process *scheduler_pick_fair(void);
static struct process *scheduler_select_next(void);
static void scheduler_account_runtime(struct process *proc_exec);
static void scheduler_insert_sleep(struct process *proc_exec);
static void scheduler_remove_from_sleep(struct process *proc_exec);
static void wake_sleepers(uint64_t now);
static void scheduler_preempt_running(int demote_priority);
static void reclaim_zombie(struct process *proc_exec);
static struct process *scheduler_create_thread(process_entry_t entry, size_t stack_size, thread_kind_t kind, uint8_t base_priority, int emit_event, int is_idle);
static void idle_thread(void);
static uint8_t scheduler_default_user_priority(void);
static uint8_t scheduler_default_kernel_priority(void);

extern void enter_user_mode(uint32_t entry, uint32_t stack) __attribute__((noreturn));

int process_set_session(struct process *proc_exec, sid_t session_id)
{
	if (!proc_exec)
		return -1;
	if (session_id == SECURITY_SID_INVALID)
		return -1;

	if (proc_exec->session_id == session_id)
		return 0;

	struct security_session_info info;
	if (security_session_info(session_id, &info) < 0)
		return -1;

	if (security_session_acquire(session_id) < 0)
		return -1;

	sid_t previous = proc_exec->session_id;
	proc_exec->session_id = info.sid;
	proc_exec->owner_uid = info.uid;
	proc_exec->owner_gid = info.gid;
	proc_exec->owner_permissions = info.permissions;

	if (previous != SECURITY_SID_INVALID)
		security_session_release(previous);
	if (previous != SECURITY_SID_INVALID && previous != SECURITY_SID_KERNEL && previous != security_session_root())
		security_session_destroy(previous);

	return 0;
}

void process_clear_session(struct process *proc_exec)
{
	if (!proc_exec)
		return;

	if (proc_exec->session_id != SECURITY_SID_INVALID)
		security_session_release(proc_exec->session_id);

	proc_exec->session_id = SECURITY_SID_INVALID;
	proc_exec->owner_uid = SECURITY_UID_KERNEL;
	proc_exec->owner_gid = SECURITY_GID_KERNEL;
	proc_exec->owner_permissions = SECURITY_PERMISSION_ALL;
}

sid_t process_session_id(const struct process *proc_exec)
{
	if (!proc_exec)
		return SECURITY_SID_INVALID;
	return proc_exec->session_id;
}

uid_t process_user_id(const struct process *proc_exec)
{
	if (!proc_exec)
		return SECURITY_UID_KERNEL;
	return proc_exec->owner_uid;
}

gid_t process_group_id(const struct process *proc_exec)
{
	if (!proc_exec)
		return SECURITY_GID_KERNEL;
	return proc_exec->owner_gid;
}

uint32_t process_effective_permissions(const struct process *proc_exec)
{
	if (!proc_exec)
		return SECURITY_PERMISSION_ALL;
	return proc_exec->owner_permissions;
}

static void scheduler_send_event(uint8_t action, int pid, int value, proc_state_t state)
{
	if (pid <= 0)
		return;
	if (!ipc_is_initialized())
		return;
	if (scheduler_channel_id < 0)
		scheduler_channel_id = ipc_get_service_channel(IPC_SERVICE_SCHEDULER);
	if (scheduler_channel_id < 0)
		return;

	struct scheduler_event payload;
	payload.action = action;
	payload.state = (uint8_t)state;
	payload.reserved = 0;
	payload.pid = pid;
	payload.value = value;

	ipc_channel_send(scheduler_channel_id, 0, action, 0, &payload, sizeof(payload), 0);
}

static int int_to_string(int value, char *out)
{
	if (value == 0)
	{
		out[0] = '0';
		return 1;
	}

	char temp[16];
	int idx = 0;
	while (value > 0 && idx < (int)sizeof(temp))
	{
		temp[idx++] = (char)('0' + (value % 10));
		value /= 10;
	}

	for (int i = 0; i < idx; ++i)
		out[i] = temp[idx - 1 - i];

	return idx;
}

static void log_process_event(const char *prefix, int pid)
{
	if (!prefix)
		return;

	char buffer[32];
	int idx = 0;

	while (prefix[idx] && idx < (int)(sizeof(buffer) - 1))
	{
		buffer[idx] = prefix[idx];
		++idx;
	}

	if (idx < (int)(sizeof(buffer) - 1))
	{
		char num[12];
		int num_len = int_to_string(pid, num);
		int room = (int)sizeof(buffer) - 1 - idx;
		if (num_len > room)
			num_len = room;
		for (int i = 0; i < num_len; ++i)
			buffer[idx++] = num[i];
	}

	buffer[idx] = '\0';
	klog_debug(buffer);
}

static void zero_memory(void *ptr, size_t size)
{
	uint8_t *p = (uint8_t *)ptr;
	for (size_t i = 0; i < size; ++i)
		p[i] = 0;
}

static struct process *alloc_process_slot(void)
{
	for (int i = 0; i < MAX_PROCS; ++i)
	{
		if (processes[i].state == PROC_UNUSED || processes[i].state == PROC_ZOMBIE)
		{
			zero_memory(&processes[i], sizeof(struct process));
			processes[i].pid = -1;
			processes[i].state = PROC_UNUSED;
			processes[i].stack_size = PROC_STACK_SIZE;
			processes[i].wait_channel = -1;
			processes[i].ipc_waiting = 0;
			processes[i].sched_policy = SCHED_POLICY_FAIR;
			processes[i].sched_weight = CONFIG_SCHED_DEFAULT_WEIGHT;
			processes[i].sched_deadline = 0;
			processes[i].vruntime = 0;
			for (size_t slot = 0; slot < CONFIG_PROCESS_CHANNEL_SLOTS; ++slot)
				processes[i].channel_slots[slot] = -1;
			ipc_attach_process(&processes[i]);
			return &processes[i];
		}
	}
	return NULL;
}

static uint32_t *stack_align(uint32_t *ptr)
{
	uintptr_t value = (uintptr_t)ptr;
	value &= ~(uintptr_t)0xF;
	return (uint32_t *)value;
}

static uint8_t scheduler_clamp_priority(int value)
{
	if (value < SCHED_PRIORITY_MIN)
		return (uint8_t)SCHED_PRIORITY_MIN;
	if (value > SCHED_PRIORITY_MAX)
		return (uint8_t)SCHED_PRIORITY_MAX;
	return (uint8_t)value;
}

static uint32_t scheduler_timeslice_for(uint8_t priority)
{
	uint32_t base = (CONFIG_SCHED_DEFAULT_TIMESLICE > 0u) ? CONFIG_SCHED_DEFAULT_TIMESLICE : 1u;
	int pr = (int)priority;
	if (pr < SCHED_PRIORITY_MIN)
		pr = SCHED_PRIORITY_MIN;
	if (pr > SCHED_PRIORITY_MAX)
		pr = SCHED_PRIORITY_MAX;

	uint32_t offset = (uint32_t)(pr - SCHED_PRIORITY_MIN);
	if (offset > 4u)
		offset = 4u;

	uint32_t slice = base << offset;
	if (slice == 0u)
		slice = 1u;
	return slice;
}

static void scheduler_reset_priority(struct process *proc_exec)
{
	if (!proc_exec)
		return;
	proc_exec->dynamic_priority = proc_exec->base_priority;
}

static void scheduler_demote_priority(struct process *proc_exec)
{
	if (!proc_exec)
		return;
	if (proc_exec->dynamic_priority < (uint8_t)SCHED_PRIORITY_MAX)
		proc_exec->dynamic_priority = (uint8_t)(proc_exec->dynamic_priority + 1u);
}

static void scheduler_boost_priority(struct process *proc_exec)
{
	if (!proc_exec)
		return;

	uint8_t base = proc_exec->base_priority;
	uint8_t target = base;

#if CONFIG_SCHED_MAX_DYNAMIC_BOOST > 0
	if (base > (uint8_t)SCHED_PRIORITY_MIN)
	{
		uint8_t max_boost = (uint8_t)CONFIG_SCHED_MAX_DYNAMIC_BOOST;
		uint8_t distance = (uint8_t)(base - (uint8_t)SCHED_PRIORITY_MIN);
		if (max_boost > distance)
			max_boost = distance;
		target = (uint8_t)(base - max_boost);
	}
#endif

	proc_exec->dynamic_priority = scheduler_clamp_priority(target);
}

static void scheduler_arm_timeslice(struct process *proc_exec)
{
	if (!proc_exec)
		return;
	proc_exec->time_slice_ticks = scheduler_timeslice_for(proc_exec->dynamic_priority);
	proc_exec->time_slice_remaining = proc_exec->time_slice_ticks;
}

static void scheduler_enqueue_ready(struct process *proc_exec)
{
	if (!proc_exec || proc_exec == idle_process)
		return;
	if (proc_exec->on_run_queue)
		return;

	uint8_t priority = scheduler_clamp_priority(proc_exec->dynamic_priority);
	struct run_queue *queue = &ready_queues[priority];

	proc_exec->next_run = NULL;
	if (!queue->head)
	{
		queue->head = proc_exec;
		queue->tail = proc_exec;
	}
	else
	{
		queue->tail->next_run = proc_exec;
		queue->tail = proc_exec;
	}

	ready_bitmap |= (1u << priority);
	proc_exec->on_run_queue = 1;
}

static void scheduler_remove_from_ready(struct process *proc_exec)
{
	if (!proc_exec)
		return;

	for (int priority = SCHED_PRIORITY_MIN; priority <= SCHED_PRIORITY_MAX; ++priority)
	{
		struct run_queue *queue = &ready_queues[priority];
		struct process *prev = NULL;
		struct process *iter = queue->head;
		while (iter)
		{
			if (iter == proc_exec)
			{
				if (prev)
					prev->next_run = iter->next_run;
				else
					queue->head = iter->next_run;

				if (queue->tail == iter)
					queue->tail = prev;

				if (!queue->head)
					ready_bitmap &= ~(1u << priority);

				iter->next_run = NULL;
				iter->on_run_queue = 0;
				return;
			}
			prev = iter;
			iter = iter->next_run;
		}
	}
}

static struct process *scheduler_dequeue_next(void)
{
	for (int priority = SCHED_PRIORITY_MIN; priority <= SCHED_PRIORITY_MAX; ++priority)
	{
		if ((ready_bitmap & (1u << priority)) == 0u)
			continue;

		struct run_queue *queue = &ready_queues[priority];
		struct process *proc_exec = queue->head;
		if (!proc_exec)
		{
			ready_bitmap &= ~(1u << priority);
			queue->tail = NULL;
			continue;
		}

		queue->head = proc_exec->next_run;
		if (!queue->head)
		{
			queue->tail = NULL;
			ready_bitmap &= ~(1u << priority);
		}

		proc_exec->next_run = NULL;
		proc_exec->on_run_queue = 0;
		return proc_exec;
	}
	return NULL;
}

static struct process *scheduler_pick_deadline(void)
{
	struct process *best = NULL;
	uint64_t best_deadline = 0;

	for (int priority = SCHED_PRIORITY_MIN; priority <= SCHED_PRIORITY_MAX; ++priority)
	{
		struct run_queue *queue = &ready_queues[priority];
		for (struct process *iter = queue->head; iter; iter = iter->next_run)
		{
			if (iter->sched_policy != SCHED_POLICY_DEADLINE || iter->sched_deadline == 0)
				continue;
			if (!best || iter->sched_deadline < best_deadline)
			{
				best = iter;
				best_deadline = iter->sched_deadline;
			}
		}
	}

	if (best)
		scheduler_remove_from_ready(best);
	return best;
}

static struct process *scheduler_pick_fair(void)
{
	struct process *best = NULL;
	uint64_t best_vr = 0;

	for (int priority = SCHED_PRIORITY_MIN; priority <= SCHED_PRIORITY_MAX; ++priority)
	{
		struct run_queue *queue = &ready_queues[priority];
		for (struct process *iter = queue->head; iter; iter = iter->next_run)
		{
			if (iter->sched_policy != SCHED_POLICY_FAIR)
				continue;
			if (!best || iter->vruntime < best_vr)
			{
				best = iter;
				best_vr = iter->vruntime;
			}
		}
	}

	if (best)
		scheduler_remove_from_ready(best);
	return best;
}

static struct process *scheduler_select_next(void)
{
	struct process *proc_exec = scheduler_pick_deadline();
	if (proc_exec)
		return proc_exec;
	proc_exec = scheduler_pick_fair();
	if (proc_exec)
		return proc_exec;
	return scheduler_dequeue_next();
}

/* Implement unsigned 64/32 division without relying on libgcc helpers. */
static uint64_t scheduler_div_u64_u32(uint64_t value, uint32_t divisor)
{
	if (!divisor)
		return 0;

	uint64_t quotient = 0;
	uint64_t remainder = 0;

	for (int shift = 63; shift >= 0; --shift)
	{
		remainder = (remainder << 1) | ((value >> shift) & 1ULL);
		if (remainder >= divisor)
		{
			remainder -= divisor;
			quotient |= (1ULL << shift);
		}
	}

	return quotient;
}

static void scheduler_account_runtime(struct process *proc_exec)
{
	if (!proc_exec || proc_exec == idle_process)
		return;
	if (proc_exec->sched_policy != SCHED_POLICY_FAIR)
		return;

	uint32_t used = proc_exec->time_slice_ticks;
	if (proc_exec->time_slice_remaining <= proc_exec->time_slice_ticks)
		used -= proc_exec->time_slice_remaining;

	if (used == 0)
		return;

	uint32_t weight = proc_exec->sched_weight ? proc_exec->sched_weight : CONFIG_SCHED_DEFAULT_WEIGHT;
	uint64_t scaled = scheduler_div_u64_u32((uint64_t)used * (uint64_t)CONFIG_SCHED_BASE_WEIGHT, weight);
	if (scaled == 0)
		scaled = 1;
	proc_exec->vruntime += scaled;
}

static void scheduler_insert_sleep(struct process *proc_exec)
{
	if (!proc_exec)
		return;

	scheduler_remove_from_sleep(proc_exec);

	if (!sleep_list || proc_exec->wake_deadline < sleep_list->wake_deadline)
	{
		proc_exec->next_sleep = sleep_list;
		sleep_list = proc_exec;
		return;
	}

	struct process *iter = sleep_list;
	while (iter->next_sleep && iter->next_sleep->wake_deadline <= proc_exec->wake_deadline)
		iter = iter->next_sleep;

	proc_exec->next_sleep = iter->next_sleep;
	iter->next_sleep = proc_exec;
}

static void scheduler_remove_from_sleep(struct process *proc_exec)
{
	if (!proc_exec || !sleep_list)
		return;

	if (sleep_list == proc_exec)
	{
		sleep_list = proc_exec->next_sleep;
		proc_exec->next_sleep = NULL;
		return;
	}

	struct process *prev = sleep_list;
	struct process *iter = sleep_list->next_sleep;
	while (iter)
	{
		if (iter == proc_exec)
		{
			prev->next_sleep = iter->next_sleep;
			iter->next_sleep = NULL;
			return;
		}
		prev = iter;
		iter = iter->next_sleep;
	}
}

static void wake_sleepers(uint64_t now)
{
	while (sleep_list && sleep_list->wake_deadline <= now)
	{
		struct process *proc_exec = sleep_list;
		sleep_list = proc_exec->next_sleep;
		proc_exec->next_sleep = NULL;
		proc_exec->wake_deadline = 0;
		scheduler_boost_priority(proc_exec);
		proc_exec->state = PROC_READY;
		scheduler_enqueue_ready(proc_exec);
	}
}

static void scheduler_preempt_running(int demote_priority)
{
	struct process *proc_exec = current_process;
	if (!proc_exec)
		return;

	if (proc_exec == idle_process)
	{
		context_switch(&proc_exec->ctx, &scheduler_ctx);
		proc_exec->state = PROC_RUNNING;
		return;
	}

	if (demote_priority)
		scheduler_demote_priority(proc_exec);

	proc_exec->state = PROC_READY;
	scheduler_enqueue_ready(proc_exec);
	context_switch(&proc_exec->ctx, &scheduler_ctx);
	proc_exec->state = PROC_RUNNING;
}

static void reclaim_zombie(struct process *proc_exec)
{
	if (!proc_exec || proc_exec->state != PROC_ZOMBIE)
		return;

	int pid = proc_exec->pid;
	int exit_code = proc_exec->exit_code;

	scheduler_remove_from_sleep(proc_exec);
	proc_exec->on_run_queue = 0;
	proc_exec->next_run = NULL;
	if (proc_exec->pmd_image)
	{
		pmd_unload_elf32(&proc_exec->address_space, proc_exec->pmd_image);
		kfree(proc_exec->pmd_image);
		proc_exec->pmd_image = NULL;
	}
	paging_address_space_destroy(&proc_exec->address_space);

	proc_exec->pid = -1;
	proc_exec->state = PROC_UNUSED;
	proc_exec->channel_count = 0;
	proc_exec->wait_channel = -1;
	proc_exec->ipc_waiting = 0;
	proc_exec->exit_code = 0;
	proc_exec->ctx.esp = 0;
	proc_exec->entry = NULL;
	proc_exec->native_user_mode = 0;
	proc_exec->time_slice_ticks = 0;
	proc_exec->time_slice_remaining = 0;
	proc_exec->wake_deadline = 0;
	proc_exec->kind = THREAD_KIND_KERNEL;
	proc_exec->base_priority = scheduler_clamp_priority(SCHED_PRIORITY_MAX);
	proc_exec->dynamic_priority = proc_exec->base_priority;
	proc_exec->sched_policy = SCHED_POLICY_FAIR;
	proc_exec->sched_weight = CONFIG_SCHED_DEFAULT_WEIGHT;
	proc_exec->sched_deadline = 0;
	proc_exec->vruntime = 0;
	proc_exec->owner_uid = SECURITY_UID_KERNEL;
	proc_exec->owner_gid = SECURITY_GID_KERNEL;
	proc_exec->owner_permissions = SECURITY_PERMISSION_ALL;
	proc_exec->session_id = SECURITY_SID_INVALID;
	for (size_t slot = 0; slot < CONFIG_PROCESS_CHANNEL_SLOTS; ++slot)
		proc_exec->channel_slots[slot] = -1;
	ipc_attach_process(proc_exec);

	scheduler_send_event(SCHED_EVENT_RECLAIM, pid, exit_code, PROC_UNUSED);
}

static int acquire_pid(void)
{
	if (next_pid <= 0)
		next_pid = 1;
	return next_pid++;
}

static uint8_t scheduler_default_user_priority(void)
{
	int candidate = SCHED_PRIORITY_MIN + 1;
	if (candidate > SCHED_PRIORITY_MAX)
		candidate = SCHED_PRIORITY_MAX;
	return scheduler_clamp_priority(candidate);
}

static uint8_t scheduler_default_kernel_priority(void)
{
	return scheduler_clamp_priority(SCHED_PRIORITY_MIN);
}

static void thread_entry_trampoline(void)
{
	struct process *proc_exec = current_process;
	if (proc_exec && proc_exec->entry)
		proc_exec->entry();
}

static void pmd_thread_entry(void)
{
	struct process *proc_exec = current_process;
	if (!proc_exec || !proc_exec->native_user_mode || !proc_exec->pmd_image)
	{
		process_exit(-1);
		for (;;)
			__asm__ __volatile__("hlt");
	}

	enter_user_mode(proc_exec->pmd_image->entry,
	                proc_exec->pmd_image->stack_pointer);
}

extern void process_exit(int code);

static void thread_bootstrap(void)
{
	__asm__ __volatile__(
		"call thread_entry_trampoline\n"
		"push $0\n"
		"call process_exit\n"
		"1: hlt\n"
		"jmp 1b\n"
	);
}

static struct process *scheduler_create_thread(process_entry_t entry, size_t stack_size, thread_kind_t kind, uint8_t base_priority, int emit_event, int is_idle)
{
	if (!entry)
		return NULL;

	if (stack_size == 0 || stack_size > PROC_STACK_SIZE)
		stack_size = PROC_STACK_SIZE;

	struct process *proc_exec = alloc_process_slot();
	if (!proc_exec)
		return NULL;

	proc_exec->kind = kind;
	proc_exec->base_priority = scheduler_clamp_priority(base_priority);
	proc_exec->dynamic_priority = proc_exec->base_priority;
	proc_exec->sched_policy = SCHED_POLICY_FAIR;
	proc_exec->sched_weight = CONFIG_SCHED_DEFAULT_WEIGHT;
	proc_exec->sched_deadline = 0;
	proc_exec->vruntime = 0;
	proc_exec->state = PROC_READY;
	proc_exec->entry = entry;
	proc_exec->pmd_image = NULL;
	proc_exec->native_user_mode = 0;
	proc_exec->stack_size = stack_size;
	proc_exec->time_slice_ticks = 0;
	proc_exec->time_slice_remaining = 0;
	proc_exec->on_run_queue = 0;
	proc_exec->wake_deadline = 0;
	proc_exec->next_run = NULL;
	proc_exec->next_sleep = NULL;
	proc_exec->channel_count = 0;
	proc_exec->wait_channel = -1;
	proc_exec->exit_code = 0;

	proc_exec->pid = is_idle ? 0 : acquire_pid();

	uint32_t *stack_top = stack_align((uint32_t *)(proc_exec->stack + stack_size));
	uint32_t *sp = stack_top;
	*--sp = (uint32_t)thread_bootstrap; /* return address */
	*--sp = 0u;                         /* saved ebp */
	*--sp = 0x202u;                     /* saved eflags */
	*--sp = 0u;                         /* saved eax */
	*--sp = 0u;                         /* saved ebx */
	*--sp = 0u;                         /* saved ecx */
	*--sp = 0u;                         /* saved edx */
	*--sp = 0u;                         /* saved esi */
	*--sp = 0u;                         /* saved edi */
	proc_exec->ctx.esp = (uint32_t)sp;

	sid_t target_session = security_session_kernel();
	if (kind == THREAD_KIND_USER)
	{
		sid_t inherited = SECURITY_SID_INVALID;
		if (current_process)
			inherited = process_session_id(current_process);
		if (inherited == SECURITY_SID_INVALID)
			inherited = security_session_root();
		target_session = inherited;
	}
	if (process_set_session(proc_exec, target_session) < 0)
	{
		if (target_session != SECURITY_SID_KERNEL && target_session != security_session_root())
			security_session_destroy(target_session);
		process_set_session(proc_exec, security_session_kernel());
	}

	if (!is_idle)
	{
		scheduler_arm_timeslice(proc_exec);
		scheduler_enqueue_ready(proc_exec);
	}
	else
	{
		scheduler_arm_timeslice(proc_exec);
		idle_process = proc_exec;
	}

	if (emit_event && proc_exec->pid > 0)
	{
		log_process_event("process: created pid ", proc_exec->pid);
		scheduler_send_event(SCHED_EVENT_CREATE, proc_exec->pid, 0, proc_exec->state);
	}

	return proc_exec;
}

static void idle_thread(void)
{
	for (;;)
		__asm__ __volatile__("sti\n\thlt");
}

void process_system_init(void)
{
	for (int i = 0; i < MAX_PROCS; ++i)
	{
		processes[i].pid = -1;
		processes[i].state = PROC_UNUSED;
		processes[i].stack_size = PROC_STACK_SIZE;
		processes[i].channel_count = 0;
		processes[i].wait_channel = -1;
		processes[i].ipc_waiting = 0;
		processes[i].exit_code = 0;
		processes[i].on_run_queue = 0;
		processes[i].sched_policy = SCHED_POLICY_FAIR;
		processes[i].sched_weight = CONFIG_SCHED_DEFAULT_WEIGHT;
		processes[i].sched_deadline = 0;
		processes[i].vruntime = 0;
		processes[i].owner_uid = SECURITY_UID_KERNEL;
		processes[i].owner_gid = SECURITY_GID_KERNEL;
		processes[i].owner_permissions = SECURITY_PERMISSION_ALL;
		processes[i].session_id = SECURITY_SID_INVALID;
		processes[i].next_run = NULL;
		processes[i].next_sleep = NULL;
		processes[i].wake_deadline = 0;
		processes[i].time_slice_ticks = 0;
		processes[i].time_slice_remaining = 0;
		processes[i].address_space.page_directory = NULL;
		processes[i].address_space.user_page_table = NULL;
		processes[i].pmd_image = NULL;
		processes[i].native_user_mode = 0;
		for (size_t slot = 0; slot < CONFIG_PROCESS_CHANNEL_SLOTS; ++slot)
			processes[i].channel_slots[slot] = -1;
		ipc_attach_process(&processes[i]);
	}

	for (int i = 0; i < SCHED_PRIORITY_LEVELS; ++i)
	{
		ready_queues[i].head = NULL;
		ready_queues[i].tail = NULL;
	}

	ready_bitmap = 0;
	scheduler_ctx.esp = 0;
	current_process = NULL;
	idle_process = NULL;
	sleep_list = NULL;
	next_pid = 1;
	scheduler_active = 0;
	scheduler_channel_id = ipc_is_initialized() ? ipc_get_service_channel(IPC_SERVICE_SCHEDULER) : -1;

	if (!scheduler_create_thread(idle_thread, PROC_STACK_SIZE, THREAD_KIND_KERNEL, SCHED_PRIORITY_MAX, 0, 1))
		klog_error("scheduler: failed to create idle thread");
}

struct process *process_lookup(int pid)
{
	if (pid <= 0)
		return NULL;

	for (int i = 0; i < MAX_PROCS; ++i)
	{
		if (processes[i].pid == pid && processes[i].state != PROC_UNUSED)
			return &processes[i];
	}
	return NULL;
}

int process_create(void (*entry)(void), size_t stack_size)
{
	struct process *proc_exec = scheduler_create_thread(entry, stack_size, THREAD_KIND_USER, scheduler_default_user_priority(), 1, 0);
	int pid = proc_exec ? proc_exec->pid : -1;
	if (pid > 0)
		debug_publish_task_list();
	return pid;
}

int process_create_kernel(void (*entry)(void), size_t stack_size)
{
	struct process *proc_exec = scheduler_create_thread(entry, stack_size, THREAD_KIND_KERNEL, scheduler_default_kernel_priority(), 1, 0);
	int pid = proc_exec ? proc_exec->pid : -1;
	if (pid > 0)
		debug_publish_task_list();
	return pid;
}

int process_create_pmd(const void *image, size_t image_size)
{
	return process_create_pmd_named(image, image_size, "PMD app");
}

int process_create_pmd_named(const void *image, size_t image_size, const char *title)
{
	/* Reserve this app's own terminal window first. PMD apps used to
	 * borrow the shell terminal (one at a time), so opening Files
	 * replaced the Terminal and opening Browser while another app ran
	 * failed silently. Now up to TERMINAL_MAX_PMD_SESSIONS apps run
	 * stacked in their own windows. */
	int session = terminal_pmd_session_reserve(title);
	if (session < 0)
	{
		klog_error("pmd: no free terminal window for app");
		return -1;
	}

	struct paging_address_space address_space = { 0 };
	struct pmd_loaded_image *loaded =
		(struct pmd_loaded_image *)kalloc(sizeof(*loaded));
	if (!loaded)
	{
		klog_error("pmd: launch: out of memory for loader state");
		terminal_pmd_session_cancel(session);
		return -1;
	}

	if (paging_address_space_create(&address_space) < 0)
	{
		klog_error("pmd: launch: address space create failed");
		terminal_pmd_session_cancel(session);
		kfree(loaded);
		return -1;
	}
	if (pmd_load_elf32(image, image_size, &address_space, loaded) < 0)
	{
		klog_error("pmd: launch: ELF load failed");
		terminal_pmd_session_cancel(session);
		paging_address_space_destroy(&address_space);
		kfree(loaded);
		return -1;
	}

	uint32_t flags;
	__asm__ __volatile__("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
	struct process *proc_exec =
		scheduler_create_thread(pmd_thread_entry, PROC_STACK_SIZE,
		                        THREAD_KIND_USER, scheduler_default_user_priority(),
		                        1, 0);
	int pid = proc_exec ? proc_exec->pid : -1;
	if (proc_exec)
	{
		proc_exec->address_space = address_space;
		proc_exec->pmd_image = loaded;
		proc_exec->native_user_mode = 1;
		address_space.page_directory = NULL;
		address_space.user_page_table = NULL;
	}
	__asm__ __volatile__("pushl %0; popfl" : : "r"(flags) : "memory");

	if (!proc_exec)
	{
		klog_error("pmd: launch: thread create failed");
		terminal_pmd_session_cancel(session);
		pmd_unload_elf32(&address_space, loaded);
		paging_address_space_destroy(&address_space);
		kfree(loaded);
		return -1;
	}
	/* Give the app its window and key queue. If the window cannot be
	 * created the app will exit on its first tty read (-1), which is
	 * reported here rather than hanging. */
	if (terminal_pmd_session_attach(session, pid) < 0)
		klog_error("pmd: could not create app terminal window");
	debug_publish_task_list();
	return pid;
}

struct process *process_current(void)
{
	return current_process;
}

int process_set_scheduler(int pid, uint8_t policy, uint32_t weight, uint64_t deadline_ticks)
{
	struct process *proc_exec = NULL;
	if (pid <= 0)
		proc_exec = process_current();
	else
		proc_exec = process_lookup(pid);

	if (!proc_exec)
		return -1;

	if (policy != SCHED_POLICY_FAIR && policy != SCHED_POLICY_DEADLINE)
		return -1;

	if (policy == SCHED_POLICY_FAIR)
	{
		uint32_t effective = weight ? weight : CONFIG_SCHED_DEFAULT_WEIGHT;
		proc_exec->sched_policy = SCHED_POLICY_FAIR;
		proc_exec->sched_weight = effective;
		proc_exec->sched_deadline = 0;
		return 0;
	}

	uint64_t now = get_ticks();
	uint64_t deadline = deadline_ticks;
	if (deadline != 0 && deadline < now)
		deadline = now + deadline_ticks;

	proc_exec->sched_policy = SCHED_POLICY_DEADLINE;
	proc_exec->sched_weight = weight ? weight : CONFIG_SCHED_DEFAULT_WEIGHT;
	proc_exec->sched_deadline = deadline;
	return 0;
}

void process_wake(struct process *proc_exec)
{
	if (!proc_exec || proc_exec->state != PROC_WAITING)
		return;

	scheduler_remove_from_sleep(proc_exec);
	scheduler_boost_priority(proc_exec);
	proc_exec->state = PROC_READY;
	scheduler_enqueue_ready(proc_exec);
}

void process_block_current(void)
{
	struct process *proc_exec = current_process;
	if (!proc_exec || proc_exec == idle_process)
		return;

	proc_exec->state = PROC_WAITING;
	proc_exec->time_slice_remaining = 0;
	context_switch(&proc_exec->ctx, &scheduler_ctx);
	proc_exec->state = PROC_RUNNING;
}

void process_sleep(uint32_t ticks)
{
	struct process *proc_exec = current_process;
	if (!proc_exec || proc_exec == idle_process)
		return;

	if (ticks == 0u)
		ticks = 1u;

	uint64_t now = get_ticks();
	proc_exec->wake_deadline = now + (uint64_t)ticks;
	proc_exec->state = PROC_WAITING;
	proc_exec->time_slice_remaining = 0;
	scheduler_insert_sleep(proc_exec);
	context_switch(&proc_exec->ctx, &scheduler_ctx);
	proc_exec->state = PROC_RUNNING;
}

void process_yield(void)
{
	struct process *proc_exec = current_process;
	if (!proc_exec || proc_exec == idle_process)
		return;

	scheduler_reset_priority(proc_exec);
	proc_exec->state = PROC_READY;
	proc_exec->time_slice_remaining = 0;
	scheduler_enqueue_ready(proc_exec);
	context_switch(&proc_exec->ctx, &scheduler_ctx);
	proc_exec->state = PROC_RUNNING;
}

void process_exit(int code)
{
	struct process *proc_exec = current_process;
	if (!proc_exec)
		return;

    process_clear_session(proc_exec);
    terminal_input_release(proc_exec->pid);
	gui_window_destroy_owner(proc_exec->pid);

	ipc_process_cleanup(proc_exec);
 	service_handle_exit(proc_exec->pid);

	scheduler_remove_from_sleep(proc_exec);
	proc_exec->on_run_queue = 0;
	proc_exec->next_run = NULL;

	proc_exec->exit_code = code;
	proc_exec->state = PROC_ZOMBIE;
	log_process_event("process: exit pid ", proc_exec->pid);
	scheduler_send_event(SCHED_EVENT_EXIT, proc_exec->pid, code, proc_exec->state);
	debug_publish_task_list();
	context_switch(&proc_exec->ctx, &scheduler_ctx);

	for (;;)
		__asm__ __volatile__("hlt");
}

void process_schedule(void)
{
	if (scheduler_active)
		return;

	scheduler_active = 1;

	while (1)
	{
		wake_sleepers(get_ticks());

		struct process *next = scheduler_select_next();
		if (!next)
			next = idle_process;

		thread_cpu_owned = 0;
		current_process = next;
		next->state = PROC_RUNNING;
		scheduler_arm_timeslice(next);
		paging_switch(&next->address_space);
		gdt_set_kernel_stack((uint32_t)(uintptr_t)(next->stack + next->stack_size));

		/* Park with interrupts disabled so no timer tick can land between
		 * the ownership flag and the switch; the thread re-enables them via
		 * its saved EFLAGS (0x202). */
		__asm__ __volatile__("cli" ::: "memory");
		thread_cpu_owned = 1;
		context_switch(&scheduler_ctx, &next->ctx);

		/* Any resume point lands here (thread blocked/yielded/preempted).
		 * The parked frame was saved with IF=0: reclaim ownership first,
		 * then re-enable interrupts for bookkeeping. */
		thread_cpu_owned = 0;
		__asm__ __volatile__("sti" ::: "memory");

		struct process *finished = current_process;
		scheduler_account_runtime(finished);
		if (finished && finished->state == PROC_ZOMBIE)
		{
			int pid = finished->pid;
			reclaim_zombie(finished);
			if (pid > 0)
				log_process_event("process: reclaimed pid ", pid);
			debug_publish_task_list();
		}

		if (finished && finished->state == PROC_READY && finished != idle_process && !finished->on_run_queue)
			scheduler_enqueue_ready(finished);

		current_process = NULL;
	}
}

int process_count(void)
{
	int total = 0;
	for (int i = 0; i < MAX_PROCS; ++i)
	{
		if (processes[i].state != PROC_UNUSED && processes[i].pid > 0)
			++total;
	}
	return total;
}

size_t process_snapshot(struct process_info *out, size_t max_entries)
{
	if (!out || max_entries == 0)
		return 0;

	size_t count = 0;
	for (int i = 0; i < MAX_PROCS && count < max_entries; ++i)
	{
		struct process *proc_exec = &processes[i];
		if (proc_exec->state == PROC_UNUSED || proc_exec->pid <= 0)
			continue;

		struct process_info *slot = &out[count++];
		slot->pid = proc_exec->pid;
		slot->state = proc_exec->state;
		slot->kind = proc_exec->kind;
		slot->base_priority = proc_exec->base_priority;
		slot->dynamic_priority = proc_exec->dynamic_priority;
		slot->sched_policy = proc_exec->sched_policy;
		slot->sched_weight = proc_exec->sched_weight;
		slot->sched_deadline = proc_exec->sched_deadline;
		slot->vruntime = proc_exec->vruntime;
		slot->time_slice_remaining = proc_exec->time_slice_remaining;
		slot->time_slice_ticks = proc_exec->time_slice_ticks;
		slot->wake_deadline = proc_exec->wake_deadline;
		slot->stack_pointer = proc_exec->ctx.esp;
		slot->stack_size = proc_exec->stack_size;
		slot->owner_uid = proc_exec->owner_uid;
		slot->owner_gid = proc_exec->owner_gid;
		slot->owner_permissions = proc_exec->owner_permissions;
		slot->session_id = proc_exec->session_id;
	}

	return count;
}

void process_debug_list(void)
{
	static const char *state_names[] = {
		"UNUSED",
		"READY",
		"RUNNING",
		"WAITING",
		"ZOMBIE"
	};

	struct process_info snapshot[MAX_PROCS];
	size_t count = process_snapshot(snapshot, MAX_PROCS);
	vga_write_line("PID  STATE    KIND  PRI(base/dyn)  REM  TICKS");
	for (size_t i = 0; i < count; ++i)
	{
		const struct process_info *info = &snapshot[i];
		const char *state = state_names[info->state];
		char buffer[80];
		int idx = int_to_string(info->pid, buffer);
		while (idx < 4)
			buffer[idx++] = ' ';
		buffer[idx++] = ' ';
		for (int j = 0; state[j] && idx < (int)(sizeof(buffer) - 1); ++j)
			buffer[idx++] = state[j];
		while (idx < 12)
			buffer[idx++] = ' ';
		buffer[idx++] = ' ';
		buffer[idx++] = (info->kind == THREAD_KIND_USER) ? 'U' : 'K';
		buffer[idx++] = ' ';
		buffer[idx++] = ' ';
		idx += int_to_string((int)info->base_priority, buffer + idx);
		buffer[idx++] = '/';
		idx += int_to_string((int)info->dynamic_priority, buffer + idx);
		buffer[idx++] = ' ';
		buffer[idx++] = ' ';
		idx += int_to_string((int)info->time_slice_remaining, buffer + idx);
		buffer[idx++] = ' ';
		buffer[idx++] = ' ';
		idx += int_to_string((int)info->time_slice_ticks, buffer + idx);
		buffer[idx] = '\0';
		vga_write_line(buffer);
	}
}

void process_scheduler_tick(void)
{
	if (!scheduler_active)
		return;

	uint64_t now = get_ticks();
	wake_sleepers(now);

	/* Only a thread that actually owns the CPU may be preempted. When the
	 * scheduler loop (boot stack) is executing, current_process is merely
	 * the parked/stale pointer and must never be switched away. */
	if (!thread_cpu_owned)
		return;

	struct process *proc_exec = current_process;
	if (!proc_exec)
		return;

	if (proc_exec == idle_process)
	{
		if (ready_bitmap != 0u)
			scheduler_preempt_running(0);
		return;
	}

	if (proc_exec->time_slice_remaining > 0)
		--proc_exec->time_slice_remaining;

	if (proc_exec->time_slice_remaining == 0)
		scheduler_preempt_running(1);
}
/* New scheduler implementation will be inserted here */
