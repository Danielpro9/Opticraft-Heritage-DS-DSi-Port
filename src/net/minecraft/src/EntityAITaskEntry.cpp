#include "EntityAITaskEntry.h"

#include "EntityAIBase.h"

EntityAITaskEntry::EntityAITaskEntry(EntityAITasks *owner, int_t taskPriority, EntityAIBase *taskAction) :
	action(taskAction), priority(taskPriority), tasks(owner), executing(false)
{
}

EntityAITaskEntry::EntityAITaskEntry(EntityAITaskEntry &&other) noexcept :
	action(other.action), priority(other.priority), tasks(other.tasks), executing(other.executing),
	mutexBits(other.mutexBits), continuous(other.continuous)
{
	other.action = nullptr;
}

EntityAITaskEntry::~EntityAITaskEntry()
{
	delete action;
}
