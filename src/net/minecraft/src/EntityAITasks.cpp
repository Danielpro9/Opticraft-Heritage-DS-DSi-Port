#include "EntityAITasks.h"

#include <algorithm>

#include "EntityAIBase.h"
#include "EntityAITaskEntry.h"

EntityAITasks::EntityAITasks() = default;

EntityAITasks::~EntityAITasks() = default;

void EntityAITasks::addTask(int_t priority, EntityAIBase *action)
{
	if (action == nullptr)
		return;
	// Tasks are added while the mob is built, before any runs; should one be
	// added later, the running ones are pointed into the grown array again.
	const bool remap = tasksToDo.size() == tasksToDo.capacity() && !executingTasks.empty();
	std::vector<std::size_t> executingIndex;
	if (remap)
		for (EntityAITaskEntry *running : executingTasks)
			executingIndex.push_back(static_cast<std::size_t>(running - tasksToDo.data()));
	tasksToDo.emplace_back(this, priority, action);
	EntityAITaskEntry &entry = tasksToDo.back();
	entry.mutexBits = action->getMutexBits();
	entry.continuous = action->isContinuous();
	if (remap)
		for (std::size_t i = 0; i < executingTasks.size(); ++i)
			executingTasks[i] = tasksToDo.data() + executingIndex[i];
}

void EntityAITasks::onUpdateTasks(bool evaluateTransitions)
{
	// The tasks that start this tick, in order. A mob has a handful of tasks:
	// a fixed array instead of a heap vector allocated on every tick that
	// starts one (a vector only when one has more than kInline).
	constexpr std::size_t kInline = 16;
	EntityAITaskEntry *startingInline[kInline];
	std::size_t startingCount = 0;
	std::vector<EntityAITaskEntry *> startingOverflow;
	for (EntityAITaskEntry &ownedEntry : tasksToDo)
	{
		EntityAITaskEntry *entry = &ownedEntry;
		bool executing = isExecuting(entry);
		if (executing)
		{
			// Even a throttled decision tick must retire invalid running tasks.
			// Only the search for NEW work is deferred; otherwise an attack,
			// avoidance or target task can continue for several stale ticks.
			if (!canUse(entry) || !entry->action->continueExecuting())
			{
				entry->action->resetTask();
				removeExecuting(entry);
				executing = false;
			}
		}

		if (evaluateTransitions && !executing && canUse(entry) && entry->action->shouldExecute())
		{
			if (startingCount < kInline)
				startingInline[startingCount++] = entry;
			else
				startingOverflow.push_back(entry);
			executingTasks.push_back(entry);
			entry->executing = true;
		}
	}

	for (std::size_t i = 0; i < startingCount; ++i)
		startingInline[i]->action->startExecuting();
	for (EntityAITaskEntry *entry : startingOverflow)
		entry->action->startExecuting();
	for (EntityAITaskEntry *entry : executingTasks)
		entry->action->updateTask();
}

bool EntityAITasks::canUse(EntityAITaskEntry *entry) const
{
	for (EntityAITaskEntry *other : executingTasks)
	{
		if (other == entry)
			continue;

		if (entry->priority >= other->priority)
		{
			if (!areTasksCompatible(entry, other))
				return false;
		}
		else if (!other->continuous)
		{
			return false;
		}
	}
	return true;
}

bool EntityAITasks::areTasksCompatible(EntityAITaskEntry *first, EntityAITaskEntry *second) const
{
	return (first->mutexBits & second->mutexBits) == 0;
}

bool EntityAITasks::isExecuting(const EntityAITaskEntry *entry) const
{
	return entry != nullptr && entry->executing;
}

void EntityAITasks::removeExecuting(EntityAITaskEntry *entry)
{
	if (entry == nullptr || !entry->executing)
		return;
	auto it = std::find(executingTasks.begin(), executingTasks.end(), entry);
	if (it != executingTasks.end())
		executingTasks.erase(it);
	entry->executing = false;
}
