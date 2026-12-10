#pragma once

#include <memory>
#include <vector>

#include "java/Type.h"

#include "EntityAITaskEntry.h"

class EntityAIBase;

// net.minecraft.src.EntityAITasks
class EntityAITasks
{
public:
	EntityAITasks();
	~EntityAITasks();

	void addTask(int_t priority, EntityAIBase *action);
	void onUpdateTasks(bool evaluateTransitions = true);

private:
	bool canUse(EntityAITaskEntry *entry) const;
	bool areTasksCompatible(EntityAITaskEntry *first, EntityAITaskEntry *second) const;
	bool isExecuting(const EntityAITaskEntry *entry) const;
	void removeExecuting(EntityAITaskEntry *entry);

	// By value, in one block: onUpdateTasks() reads every entry each tick, and
	// one heap block per entry was a cache line (and a miss) per task.
	std::vector<EntityAITaskEntry> tasksToDo;
	std::vector<EntityAITaskEntry *> executingTasks;
};
