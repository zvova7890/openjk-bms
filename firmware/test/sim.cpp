#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include <FreeRTOS.h>
#include <task.h>
#include <libopencm3/cm3/dwt.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include "sim.h"

/* protect.cpp's, where linked */
extern "C" void vApplicationTickHook() __attribute__((weak));

uint32_t rcc_ahb_frequency = 72000000;

namespace sim
{

uint32_t now_ms;
uint16_t gpio[4] = { 0xffff, 0xffff, 0xffff, 0xffff };

namespace
{

enum State { READY, DELAY, NOTIFY, NOTIFY_UNTIL, FOREVER };

struct Task
{
	int id;
	const char *name;
	TaskFunction_t fn;
	void *arg;
	long prio;
	State st;
	uint32_t wake;
	uint32_t pending;
};

std::vector<Task *> tasks;	// [0]: the test
std::mutex mu;
std::condition_variable cv;
int running;
thread_local int self;
uint32_t cycles;


bool ready(const Task *t)
{
	switch (t->st) {
	case READY:
		return true;
	case DELAY:
		return now_ms >= t->wake;
	case NOTIFY:
		return t->pending > 0;
	case NOTIFY_UNTIL:
		return t->pending > 0 || now_ms >= t->wake;
	default:
		return false;
	}
}


/* The calling task has set its state: run the next one, back when it's
 * this one's turn again. Equal priorities take turns */
void schedule(std::unique_lock<std::mutex> &lk)
{
	int n = (int)tasks.size();
	for (;;) {
		Task *best = nullptr;
		for (int k = 1; k <= n; ++k) {
			Task *t = tasks[(self + k) % n];
			if (ready(t) && (!best || t->prio > best->prio))
				best = t;
		}
		if (best) {
			running = best->id;
			break;
		}
		++now_ms;
		if (vApplicationTickHook) {
			lk.unlock();
			vApplicationTickHook();
			lk.lock();
		}
	}
	if (running != self) {
		cv.notify_all();
		cv.wait(lk, [] { return running == self; });
	}
	tasks[self]->st = READY;
}


void block(State st, uint32_t wake)
{
	std::unique_lock<std::mutex> lk(mu);
	tasks[self]->st = st;
	tasks[self]->wake = wake;
	schedule(lk);
}


void entry(Task *t)
{
	self = t->id;
	{
		std::unique_lock<std::mutex> lk(mu);
		cv.wait(lk, [t] { return running == t->id; });
	}
	t->fn(t->arg);
	block(FOREVER, 0);
}

}


void init()
{
	tasks.push_back(new Task { 0, "test", nullptr, nullptr, -1, READY, 0, 0 });
	running = self = 0;
}


void run_for(uint32_t ms)
{
	block(ms ? DELAY : READY, now_ms + ms);
}


int current()
{
	return self;
}


bool run_until(bool (*cond)(), uint32_t max_ms)
{
	uint32_t end = now_ms + max_ms;
	while (!cond()) {
		if (now_ms >= end)
			return false;
		run_for(1);
	}
	return true;
}

}

using namespace sim;


BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t, void *arg, UBaseType_t prio,
	TaskHandle_t *handle)
{
	std::unique_lock<std::mutex> lk(mu);
	Task *t = new Task { (int)tasks.size(), name, fn, arg, (long)prio, READY, 0, 0 };
	tasks.push_back(t);
	if (handle)
		*handle = (TaskHandle_t)(intptr_t)t->id;
	std::thread(entry, t).detach();
	return pdPASS;
}


TickType_t xTaskGetTickCount()
{
	return now_ms;
}


TickType_t xTaskGetTickCountFromISR()
{
	return now_ms;
}


void vTaskDelay(TickType_t ticks)
{
	if (ticks == portMAX_DELAY)
		block(FOREVER, 0);
	else
		block(ticks ? DELAY : READY, now_ms + ticks);
}


void vTaskDelayUntil(TickType_t *last, TickType_t increment)
{
	uint32_t wake = *last + increment;
	*last = wake;
	block(wake > now_ms ? DELAY : READY, wake);
}


BaseType_t xTaskNotifyGive(TaskHandle_t handle)
{
	int id = (int)(intptr_t)handle;
	std::unique_lock<std::mutex> lk(mu);
	if (id <= 0 || id >= (int)tasks.size())
		return pdFALSE;
	++tasks[id]->pending;
	if (tasks[id]->prio > tasks[self]->prio) {
		tasks[self]->st = READY;
		schedule(lk);
	}
	return pdPASS;
}


uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait)
{
	std::unique_lock<std::mutex> lk(mu);
	Task *t = tasks[self];
	if (!t->pending && wait) {
		t->st = wait == portMAX_DELAY ? NOTIFY : NOTIFY_UNTIL;
		t->wake = now_ms + wait;
		schedule(lk);
	}
	uint32_t v = t->pending;
	t->pending = clear ? 0 : v - 1;
	return v;
}


void sim_yield()
{
	block(READY, 0);
}


bool dwt_enable_cycle_counter()
{
	return true;
}


uint32_t dwt_read_cycle_counter()
{
	return cycles += 72;
}


uint16_t gpio_get(uint32_t port, uint16_t pins)
{
	return gpio[port] & pins;
}


void gpio_set(uint32_t port, uint16_t pins)
{
	gpio[port] |= pins;
}


void gpio_clear(uint32_t port, uint16_t pins)
{
	gpio[port] &= (uint16_t)~pins;
}
