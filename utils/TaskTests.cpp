/*=====================================================================
TaskTests.cpp
-------------
Copyright Glare Technologies Limited 2020 -
Generated at 2011-10-05 22:32:02 +0100
=====================================================================*/
#include "TaskTests.h"


#if BUILD_TESTS


#include "Task.h"
#include "TaskManager.h"
#include "../utils/ConPrint.h"
#include "../utils/TestUtils.h"
#include "../utils/PlatformUtils.h"
#include "../utils/StringUtils.h"
//#include "../utils/FixedSizeAllocator.h"
#include "../utils/Timer.h"
#include "../utils/Lock.h"


namespace glare
{


class TestTask : public Task
{
public:
	TestTask(AtomicInt& x_) : x(x_) {}

	virtual void run(size_t thread_index)
	{
		//std::cout << "x: " << x << std::endl;
		// conPrint("executing task x in thread: " + toString(thread_index));
		x++;
	}

	AtomicInt& x;
};


class DestructionCountingTestTask : public Task
{
public:
	DestructionCountingTestTask(AtomicInt& destruction_count_) : destruction_count(destruction_count_) {}
	virtual ~DestructionCountingTestTask() { destruction_count++; }
	virtual void run(size_t /*thread_index*/) {}

	AtomicInt& destruction_count;
};


class LongRunningTestTask : public Task
{
public:
	LongRunningTestTask(AtomicInt& x_) : x(x_) {}

	virtual void run(size_t thread_index)
	{
		PlatformUtils::Sleep(50);
		x++;
	}

	AtomicInt& x;
};


class CancellableTestTask : public Task
{
public:
	CancellableTestTask(AtomicInt& x_) : x(x_) {}

	static int numSubTasks() { return 10; }

	virtual void run(size_t thread_index)
	{
		for(int i=0; i<numSubTasks(); ++i)
		{
			PlatformUtils::Sleep(1);
			if(should_cancel != 0)
				return;
			x++;
		}
	}

	virtual void cancelTask()
	{
		should_cancel = 1;
	}

	AtomicInt& x;

	AtomicInt should_cancel;
};


class ForLoopTaskClosure
{
public:
	ForLoopTaskClosure() {}

	std::vector<int>* touch_count;
};


class ForLoopTask : public glare::Task
{
public:
	ForLoopTask(const ForLoopTaskClosure& closure_, size_t begin_, size_t end_) : closure(closure_), begin(begin_), end(end_) {}

	virtual void run(size_t thread_index)
	{
		// conPrint("ForLoopTask::run(), begin: " + toString(begin) + ", end: " + toString(end));

		for(size_t i = begin; i < end; ++i)
		{
			(*closure.touch_count)[i]++;
		}
	}

	const ForLoopTaskClosure& closure;
	size_t begin, end;
};


// Variant that has set() method.
class ForLoopTask2 : public glare::Task
{
public:
	void set(const ForLoopTaskClosure* closure_, size_t begin_, size_t end_)
	{
		closure = closure_;
		begin = begin_;
		end = end_;
	}

	virtual void run(size_t thread_index)
	{
		// conPrint("ForLoopTask::run(), begin: " + toString(begin) + ", end: " + toString(end));

		for(size_t i = begin; i < end; ++i)
		{
			(*closure->touch_count)[i]++;
		}
	}

	const ForLoopTaskClosure* closure;
	size_t begin, end;
};


class ForLoopTaskInterleaved : public glare::Task
{
public:
	ForLoopTaskInterleaved(const ForLoopTaskClosure& closure_, size_t begin_, size_t end_, size_t stride_) : closure(closure_), begin(begin_), end(end_), stride(stride_) {}

	virtual void run(size_t thread_index)
	{
		// conPrint("ForLoopTask::run(), begin: " + toString(begin) + ", end: " + toString(end) + ", stride: + " + toString(stride));

		for(size_t i = begin; i < end; i += stride)
		{
			(*closure.touch_count)[i]++;
		}
	}

	const ForLoopTaskClosure& closure;
	size_t begin, end, stride;
};


void testForLoopTaskRun(TaskManager& task_manager, size_t N)
{
	{
		testAssert(task_manager.areAllTasksComplete());

		std::vector<int> touch_count(N, 0);

		ForLoopTaskClosure closure;
		closure.touch_count = &touch_count;

		task_manager.runParallelForTasks<ForLoopTask, ForLoopTaskClosure>(closure, 0, (int)N);

		testAssert(task_manager.areAllTasksComplete());

		for(size_t i=0; i<N; ++i)
			testAssert(touch_count[i] == 1);
	}

	// Try runParallelForTasks() with begin != 0
	{
		testAssert(task_manager.areAllTasksComplete());

		// We will add a border of elements that should be zero afterwards.
		const int border = 10;
		std::vector<int> touch_count(2*border + N, 0);

		ForLoopTaskClosure closure;
		closure.touch_count = &touch_count;

		task_manager.runParallelForTasks<ForLoopTask, ForLoopTaskClosure>(closure, border, (int)N + border);

		testAssert(task_manager.areAllTasksComplete());

		for(size_t i=0; i<border; ++i)
			testAssert(touch_count[i] == 0);

		for(size_t i=border; i<N+border; ++i)
			testAssert(touch_count[i] == 1);

		for(size_t i=N+border; i<N+border*2; ++i)
			testAssert(touch_count[i] == 0);
	}

	// Try runParallelForTasksInterleaved() with begin != 0
	{
		testAssert(task_manager.areAllTasksComplete());

		// We will add a border of elements that should be zero afterwards.
		const int border = 10;
		std::vector<int> touch_count(2*border + N, 0);

		ForLoopTaskClosure closure;
		closure.touch_count = &touch_count;

		task_manager.runParallelForTasksInterleaved<ForLoopTaskInterleaved, ForLoopTaskClosure>(closure, border, (int)N + border);

		testAssert(task_manager.areAllTasksComplete());

		for(size_t i=0; i<border; ++i)
			testAssert(touch_count[i] == 0);

		for(size_t i=border; i<N+border; ++i)
			testAssert(touch_count[i] == 1);

		for(size_t i=N+border; i<N+border*2; ++i)
			testAssert(touch_count[i] == 0);
	}

	// Test runParallelForTasks() that takes a task group
	{
		testAssert(task_manager.areAllTasksComplete());

		std::vector<int> touch_count(N, 0);

		ForLoopTaskClosure closure;
		closure.touch_count = &touch_count;

		TaskGroupRef task_group = new TaskGroup();

		task_manager.runParallelForTasks<ForLoopTask2, ForLoopTaskClosure>(&closure, 0, (int)N, task_group);
		testAssert(task_manager.areAllTasksComplete());

		for(size_t i=0; i<N; ++i)
			testAssert(touch_count[i] == 1);

		// Run again
		task_manager.runParallelForTasks<ForLoopTask2, ForLoopTaskClosure>(&closure, 0, (int)N, task_group);
		testAssert(task_manager.areAllTasksComplete());

		for(size_t i=0; i<N; ++i)
			testAssert(touch_count[i] == 2);
	}
}


void TaskTests::test()
{
	conPrint("TaskTests::test()");

	{
		TaskManager m;
	}

	{
		TaskManager m(0);
	}

	// Destroying a zero-worker manager must release every queued task's queue reference.
	{
		AtomicInt destruction_count(0);
		const int num_tasks = 3; // Exercise a queue with multiple linked nodes.
		{
			TaskManager m(0);
			for(int i=0; i<num_tasks; ++i)
				m.addTask(new DestructionCountingTestTask(destruction_count));

			testAssert(destruction_count == 0);
			// Deliberately do not drain the queue or retain any task references.
		}
		testAssert(destruction_count == num_tasks);
	}

	{
		TaskManager m(1);
	}

	{
		TaskManager m;
		m.waitForTasksToComplete();
	}

	{
		TaskManager m(0);
		m.waitForTasksToComplete();
	}

	{
		TaskManager m;
		AtomicInt exec_counter(0);
		m.addTask(new TestTask(exec_counter));
		m.waitForTasksToComplete();
		testAssert(exec_counter == 1);
	}

	// Run a quick task, but wait a bit.  This should catch any problems with the thread finishing early.
	{
		TaskManager m;
		AtomicInt exec_counter(0);
		m.addTask(new TestTask(exec_counter));

		PlatformUtils::Sleep(50);

		m.waitForTasksToComplete();
		testAssert(exec_counter == 1);
	}

	// Run a Long task, but wait quickly.  This should catch any problems with the thread finishing late.
	{
		TaskManager m;
		AtomicInt exec_counter(0);
		m.addTask(new LongRunningTestTask(exec_counter));

		m.waitForTasksToComplete();
		testAssert(exec_counter == 1);
	}

	// Test with multiple tasks
	{
		TaskManager m;
		AtomicInt exec_counter(0);

		for(int i=0; i<1000; ++i)
			m.addTask(new TestTask(exec_counter));

		m.waitForTasksToComplete();
		testAssert(exec_counter == 1000);
	}

	{
		TaskManager m;
		AtomicInt exec_counter(0);

		for(int i=0; i<1000; ++i)
			m.addTask(new TestTask(exec_counter));

		m.waitForTasksToComplete();
		testAssert(exec_counter == 1000);

		for(int i=0; i<1000; ++i)
			m.addTask(new TestTask(exec_counter));

		m.waitForTasksToComplete();
		testAssert(exec_counter == 2000);
	}

	// Test with zero worker threads (tasks should be executed in this thread)
	{
		TaskManager m(0);
		AtomicInt exec_counter(0);

		for(int i=0; i<1000; ++i)
			m.addTask(new TestTask(exec_counter));

		m.waitForTasksToComplete();
		testAssert(exec_counter == 1000);

		for(int i=0; i<1000; ++i)
			m.addTask(new TestTask(exec_counter));

		m.waitForTasksToComplete();
		testAssert(exec_counter == 2000);
	}

	// Test mem allocator
	/*{
		::FixedSizeAllocator allocator(sizeof(TestTask), 16, 8);
		TaskManager m(1, &allocator);

		for(int i=0; i<1000; ++i)
			m.addTask(new (allocator.allocate(sizeof(TestTask), 16)) TestTask(i));

		m.waitForTasksToComplete();
	}*/


	// Test for loop stuff
	{
		TaskManager m(1);

		testForLoopTaskRun(m, 0);
		testForLoopTaskRun(m, 1);
		testForLoopTaskRun(m, 2);
		testForLoopTaskRun(m, 3);
		testForLoopTaskRun(m, 4);
		testForLoopTaskRun(m, 7);
		testForLoopTaskRun(m, 8);
		testForLoopTaskRun(m, 9);
		testForLoopTaskRun(m, 16);
		testForLoopTaskRun(m, 1000000);
	}

	{
		TaskManager m(0); // zero threads

		testForLoopTaskRun(m, 0);
		testForLoopTaskRun(m, 1);
		testForLoopTaskRun(m, 2);
		testForLoopTaskRun(m, 3);
		testForLoopTaskRun(m, 4);
		testForLoopTaskRun(m, 7);
		testForLoopTaskRun(m, 8);
		testForLoopTaskRun(m, 9);
		testForLoopTaskRun(m, 16);
		testForLoopTaskRun(m, 1000000);
	}

	{
		TaskManager m; // auto-pick num threads

		testForLoopTaskRun(m, 0);
		testForLoopTaskRun(m, 1);
		testForLoopTaskRun(m, 2);
		testForLoopTaskRun(m, 3);
		testForLoopTaskRun(m, 4);
		testForLoopTaskRun(m, 7);
		testForLoopTaskRun(m, 8);
		testForLoopTaskRun(m, 9);
		testForLoopTaskRun(m, 16);
		testForLoopTaskRun(m, 1000000);
	}

	// Test runTasks()
	//{
	//	TaskManager m; // auto-pick num threads
	//	AtomicInt exec_counter(0);

	//	std::vector<Reference<glare::Task> > tasks;
	//	for(int i=0; i<10; ++i)
	//		tasks.push_back(new TestTask(exec_counter));

	//	m.runTasks(tasks);
	//	testAssert(exec_counter == 10);
	//}
	
	// Test addTasks()
	{
		TaskManager m; // auto-pick num threads
		AtomicInt exec_counter(0);

		std::vector<Reference<glare::Task> > tasks;
		for(int i=0; i<10; ++i)
			tasks.push_back(new TestTask(exec_counter));

		m.addTasks(tasks);
		m.waitForTasksToComplete();
		testAssert(exec_counter == 10);
	}

	//-------------------- Test cancelAndWaitForTasksToComplete -----------------------------

	// Test with no enqueued tasks
	{
		TaskManager m; // auto-pick num threads
		m.cancelAndWaitForTasksToComplete();
	}

	// Test with a task that can't be interrupted.
	{
		TaskManager m; // auto-pick num threads
		AtomicInt exec_counter(0);
		m.addTask(new LongRunningTestTask(exec_counter));
		PlatformUtils::Sleep(10);
		m.cancelAndWaitForTasksToComplete();
		testAssert(exec_counter == 0 || exec_counter == 1);
	}

	// Execute a single task, which does 1ms 'subtasks', then intterupt after 5ms.  We expected to see ~5 subtasks completed.
	{
		TaskManager m; // auto-pick num threads
		AtomicInt sub_exec_counter(0);

		m.addTask(new CancellableTestTask(sub_exec_counter));

		PlatformUtils::Sleep(10);
		m.cancelAndWaitForTasksToComplete();
		conPrint("Cancelling task test: num completed sub-tasks: " + toString(sub_exec_counter) + " / " + toString(CancellableTestTask::numSubTasks()));
		testAssert(sub_exec_counter >= 0 && sub_exec_counter <= CancellableTestTask::numSubTasks());
	}

	// Try with lots of tasks
	{
		TaskManager m; // auto-pick num threads
		AtomicInt sub_exec_counter(0);

		const int NUM_TASKS = 10000;
		for(int i=0; i<NUM_TASKS; ++i)
			m.addTask(new CancellableTestTask(sub_exec_counter));

		PlatformUtils::Sleep(10);
		m.cancelAndWaitForTasksToComplete();
		conPrint("Cancelling task test: num completed sub-tasks: " + toString(sub_exec_counter) + " / " + toString(NUM_TASKS));
		testAssert(sub_exec_counter >= 0 && sub_exec_counter <= (int64)NUM_TASKS * CancellableTestTask::numSubTasks());
	}

	// Test task group
	{
		TaskManager m;

		AtomicInt exec_counter(0);

		Timer timer;
		TaskGroupRef group = new TaskGroup();
		conPrint("Constructing task group took " + timer.elapsedStringNSWIthNSigFigs(4));

		const int N = 10;
		for(int i=0; i<N; ++i)
			group->tasks.push_back(new TestTask(exec_counter));

		m.runTaskGroup(group);

		Lock lock(group->num_unfinished_group_tasks_mutex);
		testAssert(group->num_unfinished_group_tasks == 0);
		testAssert(m.getNumUnfinishedTasks() == 0);
		testAssert(exec_counter == N);
	}



	// A task retained after its group is destroyed must be safe to submit independently.
	{
		AtomicInt exec_counter(0);
		TaskRef retained_task = new TestTask(exec_counter);
		TaskManager m(1); // Ensure the independent submission runs on a worker.

		{
			TaskGroupRef group = new TaskGroup();
			group->tasks.push_back(retained_task);
			m.runTaskGroup(group); // A single-task group runs on the calling thread.
			testAssert(exec_counter == 1);
		}

		// Fail deterministically before the worker can dereference a dangling group pointer.
		testAssert(retained_task->task_group == nullptr);

		m.addTask(retained_task);
		m.waitForTasksToComplete();
		testAssert(exec_counter == 2);
		testAssert(m.getNumUnfinishedTasks() == 0);
	}

	// Test addThreads() starting from 0 threads, including tasks queued before any threads exist.
	{
		TaskManager m(0);
		testAssert(m.getNumThreads() == 0);
		testAssert(m.getConcurrency() == 1);

		m.addThreads(0);
		testAssert(m.getNumThreads() == 0);

		AtomicInt exec_counter(0);
		const int N = 20;
		for(int i=0; i<N; ++i)
			m.addTask(new TestTask(exec_counter));

		m.addThreads(2);
		testAssert(m.getNumThreads() == 2);
		testAssert(m.getConcurrency() == 3);

		m.waitForTasksToComplete();
		testAssert(exec_counter == N);
		testAssert(m.getNumUnfinishedTasks() == 0);
	}

	// Test incrementally adding threads while tasks are in flight, followed by a TaskGroup.
	{
		TaskManager m(1);
		testAssert(m.getNumThreads() == 1);

		AtomicInt exec_counter(0);
		const int batch_size = 50;
		for(int round=0; round<3; ++round)
		{
			for(int i=0; i<batch_size; ++i)
				m.addTask(new TestTask(exec_counter));

			m.addThreads(1);
			testAssert(m.getNumThreads() == (size_t)(round + 2));
			testAssert(m.getConcurrency() == (size_t)(round + 3));
		}

		m.waitForTasksToComplete();
		testAssert(exec_counter == batch_size * 3);

		// Verify runTaskGroup works after adding threads.
		TaskGroupRef group = new TaskGroup();
		const int group_N = 16;
		for(int i=0; i<group_N; ++i)
			group->tasks.push_back(new TestTask(exec_counter));

		m.runTaskGroup(group);
		testAssert(exec_counter == batch_size * 3 + group_N);
		testAssert(m.getNumUnfinishedTasks() == 0);
	}


	// Perf test - fixed size allocator vs global allocator
	/*{

		const int N = 100000;
		{
			::FixedSizeAllocator allocator(sizeof(TestTask), 16, 8);
			TaskManager m(8, &allocator);
			Timer timer;
			for(int test=0; test<N; ++test)
			{
				for(int i=0; i<8; ++i)
					m.addTask(new (allocator.allocate(sizeof(TestTask), 16)) TestTask(i));

				m.waitForTasksToComplete();
			}

			conPrint("FixedSizeAllocator elapsed: " + timer.elapsedStringNPlaces(3));
		}

		{
			TaskManager m(8, NULL);
			Timer timer;
			for(int test=0; test<N; ++test)
			{
				for(int i=0; i<8; ++i)
					m.addTask(new TestTask(i));

				m.waitForTasksToComplete();
			}

			conPrint("global new/delete elapsed: " + timer.elapsedStringNPlaces(3));
		}
	}*/

	conPrint("TaskTests::test() done.");
}


} // end namespace glare 


#endif // BUILD_TESTS
