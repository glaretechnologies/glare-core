/*=====================================================================
LinearIterSet.cpp
-----------------
Copyright Glare Technologies Limited 2023 -
=====================================================================*/
#include "LinearIterSet.h"


#if BUILD_TESTS


#include "TestUtils.h"
#include "ConPrint.h"
#include "StringUtils.h"
#include "Timer.h"
#include "RefCounted.h"
#include "Reference.h"
#include "../maths/PCG32.h"
#include <set>


namespace glare
{
	
template <class T, class HashType>
void testLinearIterSetIteration(const LinearIterSet<T, HashType>& linear_iter_set, const std::set<T>& expected_set)
{
	testAssert(linear_iter_set.size() == expected_set.size());

	for(auto it = linear_iter_set.begin(); it != linear_iter_set.end(); ++it)
	{
		const T val = *it;
		testAssert(expected_set.count(val) > 0);
	}

	for(auto it = expected_set.begin(); it != expected_set.end(); ++it)
	{
		const T val = *it;
		testAssert(linear_iter_set.contains(val));
	}
}


// Counts the reference count increments and decrements Reference makes on it, for testing how many a container does.
static int64 test_ob_num_incs = 0;
static int64 test_ob_num_decs = 0;

class RefCountCountingTestOb
{
public:
	RefCountCountingTestOb() : refcount(0) {}

	void incRefCount() { refcount++; test_ob_num_incs++; }
	int64 decRefCount() { test_ob_num_decs++; return refcount--; } // Returns the previous count, as Reference expects.
	int64 getRefCount() const { return refcount; }

	int64 refcount;
};

struct RefCountCountingTestObHash
{
	size_t operator() (const Reference<RefCountCountingTestOb>& ob) const { return (size_t)ob.ptr() >> 3; }
};


static void printAndResetRefCountOps(const char* op)
{
	conPrint(std::string(op) + ": " + toString(test_ob_num_incs) + " incs, " + toString(test_ob_num_decs) + " decs");
	test_ob_num_incs = 0;
	test_ob_num_decs = 0;
}


void testLinearIterSet()
{
	conPrint("glare::LinearIterSet()");

	{
		LinearIterSet<int, std::hash<int>> set;
		std::set<int> ref_set;

		testAssert(set.size() == 0);

		testAssert(set.insert(1));
		testAssert(set.insert(2));
		testAssert(set.insert(3));

		ref_set.insert(1);
		ref_set.insert(2);
		ref_set.insert(3);

		testAssert(set.size() == 3);
		testAssert(set.contains(1));
		testLinearIterSetIteration(set, ref_set);

		// Insert something already present
		testAssert(!set.insert(3));

		testAssert(set.size() == 3);
		testAssert(set.contains(1));
		testLinearIterSetIteration(set, ref_set);

		// Remove an element
		set.erase(2);
		ref_set.erase(2);

		testAssert(set.size() == 2);
		testAssert(set.contains(1));
		testAssert(set.contains(3));
		testLinearIterSetIteration(set, ref_set);

		set.erase(1);
		ref_set.erase(1);

		testAssert(set.size() == 1);
		testAssert(set.contains(3));
		testLinearIterSetIteration(set, ref_set);

		set.erase(3);
		ref_set.erase(3);

		testAssert(set.size() == 0);
		testLinearIterSetIteration(set, ref_set);
	}


	// Count the reference count changes made by inserting and erasing References.
	{
		Reference<RefCountCountingTestOb> a = new RefCountCountingTestOb();
		Reference<RefCountCountingTestOb> b = new RefCountCountingTestOb();
		{
			LinearIterSet<Reference<RefCountCountingTestOb>, RefCountCountingTestObHash> set;
			test_ob_num_incs = 0;
			test_ob_num_decs = 0;

			testAssert(set.insert(a));
			printAndResetRefCountOps("insert a");
			testAssert(a->getRefCount() == 3); // a, the map key and the vector element.

			testAssert(!set.insert(a)); // Already present
			printAndResetRefCountOps("insert a again");
			testAssert(a->getRefCount() == 3);

			testAssert(set.insert(b));
			printAndResetRefCountOps("insert b");
			testAssert(b->getRefCount() == 3);

			testAssert(set.erase(a) == 1); // a is at index 0, so b is moved from the back into its slot.
			printAndResetRefCountOps("erase a (not at back)");
			testAssert(a->getRefCount() == 1);
			testAssert(b->getRefCount() == 3);

			testAssert(set.erase(b) == 1); // b is now at the back.
			printAndResetRefCountOps("erase b (at back)");
			testAssert(b->getRefCount() == 1);

			testAssert(set.erase(a) == 0); // Not present
			printAndResetRefCountOps("erase a again");
			testAssert(a->getRefCount() == 1);

			testAssert(set.insert(a));
			testAssert(set.insert(b));
			test_ob_num_incs = 0;
			test_ob_num_decs = 0;
		} // Destroy the set while it holds a and b.
		printAndResetRefCountOps("destroy set holding a and b");
		testAssert(a->getRefCount() == 1);
		testAssert(b->getRefCount() == 1);
	}


	conPrint("glare::LinearIterSet() done.");
}


} // end namespace glare


#endif // BUILD_TESTS

