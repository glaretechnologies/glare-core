/*=====================================================================
HashMap3.cpp
------------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#include "HashMap3.h"


#if BUILD_TESTS


#include "RefCounted.h"
#include "Reference.h"
#include "ConPrint.h"
#include "TestUtils.h"
#include "Timer.h"
#include "Hasher.h"
#include "StringUtils.h"
#include "../maths/PCG32.h"
#include "PlatformUtils.h"
#include <map>
#include <unordered_map>


template <class K, class V, class H, class P>
static void printMap(HashMap3<K, V, H, P>& m)
{
	conPrint("-----------------------------------------");
	for(size_t i=0; i<m.buckets_size; ++i)
		conPrint("bucket " + toString(i) + ": (" + toString(m.buckets[i].first) + ", " + toString(m.buckets[i].second) + ")");
}


class HashMap3TestClass : public RefCounted
{
public:
};
typedef Reference<HashMap3TestClass> HashMap3TestClassRef;


struct TestIdentityHashFunc
{
	size_t operator() (const int& x) const
	{
		return (size_t)x;
	}
};


void testHashMap3()
{
	conPrint("testHashMap3()");


	SentinelKeyEmptyPolicy<int, int> empty_policy(/*empty key=*/std::numeric_limits<int>::max());

	{
		HashMap3<int, int> m(empty_policy, /*expected num items=*/33);
		printVar(m.buckets_size);
	}

	//ReferenceValueEmptyPolicy<int, HashMap3TestClass> null_ref_empty_policy;
	//{
	//	HashMap3<int, HashMap3TestClassRef, std::hash<int>, ReferenceValueEmptyPolicy<int, HashMap3TestClass>> m(null_ref_empty_policy, /*expected num items=*/33);
	//	printVar(m.buckets_size);
	//}


	// For each bucket i, find an item that hashes to bucket i, add it, then remove it.
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		for(int b=0; b<32; ++b)
		{
			for(int x=0; ; ++x)
			{
				std::hash<int> hasher;
				const int bucket = hasher(x) % 32;
				if(bucket == b)
				{
					m.insert(std::make_pair(x, x));
					m.erase(x);
					break;
				}
			}
		}

		m.find(0); // infinite loop with naive code.
	}

	// For each bucket i, find an item that hashes to bucket 0, add it, then remove it.
	{
		HashMap3<int, int, TestIdentityHashFunc> m(/*empty key=*/std::numeric_limits<int>::max());

		m.insert(std::make_pair(31, 31));
		for(int b=30; b>=0; --b)
		{
			m.insert(std::make_pair(b, b));
			m.erase(b);
		}

		m.erase(31);

		m.find(0); // infinite loop with naive code.
	}


	// Test with storing references, so we can check we create and destroy all elements properly.
	{
		Reference<HashMap3TestClass> test_ob = new HashMap3TestClass();
		testAssert(test_ob->getRefCount() == 1);

		{
			HashMap3<int, Reference<HashMap3TestClass> > m(/*empty key=*/std::numeric_limits<int>::max());


			m.insert(std::make_pair(1, test_ob));
			testAssert(m.find(1) != m.end());
			testAssert(m.find(1)->second.getPointer() == test_ob.getPointer());

			// Add lots of items, to force an expand.
			for(int i=0; i<100; ++i)
				m.insert(std::make_pair(i, test_ob));

			for(int i=0; i<100; ++i)
			{
				testAssert(m.find(i) != m.end());
				testAssert(m.find(i)->second.getPointer() == test_ob.getPointer());
			}

		}

		testAssert(test_ob->getRefCount() == 1);
	}

	// Test erase()
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		m.insert(std::make_pair(1, 10));
		m.insert(std::make_pair(2, 20));
		m.insert(std::make_pair(3, 30));

		testAssert(m.size() == 3);

		testAssert(m.find(2) != m.end());
		m.erase(2);
		testAssert(m.find(2) == m.end());
		testAssert(m.size() == 2);

		testAssert(m.find(1) != m.end());
		m.erase(1);
		testAssert(m.find(1) == m.end());
		testAssert(m.size() == 1);

		testAssert(m.find(3) != m.end());
		m.erase(3);
		testAssert(m.find(3) == m.end());
		testAssert(m.size() == 0);

		// Check erasing a non-existent key is fine
		m.erase(100);
		testAssert(m.size() == 0);
	}

	// Test erase with references
	{
		Reference<HashMap3TestClass> test_ob = new HashMap3TestClass();
		testAssert(test_ob->getRefCount() == 1);

		{
			HashMap3<int, Reference<HashMap3TestClass> > m(/*empty key=*/std::numeric_limits<int>::max());
			
			m.insert(std::make_pair(1, test_ob));
			testAssert(test_ob->getRefCount() == 2);
			m.erase(1);
			testAssert(test_ob->getRefCount() == 1);
		}
	}

	// Test erase(iterator)
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());
		m.insert(std::make_pair(1, 10));
		m.insert(std::make_pair(2, 20));
		m.insert(std::make_pair(3, 30));

		m.erase(m.find(2));
		testAssert(m.size() == 2);
		testAssert(m.find(2) == m.end());
		testAssert(m.find(1) != m.end() && m.find(1)->second == 10);
		testAssert(m.find(3) != m.end() && m.find(3)->second == 30);
		m.invariant();
	}

	// Test erase(iterator) with collisions, so that erase() moves items back into the hole.  With the identity hash and 32 buckets,
	// keys 0, 32 and 64 all hash to bucket 0, so are in buckets 0, 1 and 2, and key 1 is displaced from bucket 1 to bucket 3.
	{
		HashMap3<int, int, TestIdentityHashFunc> m(/*empty key=*/std::numeric_limits<int>::max());
		m.insert(std::make_pair(0, 10));
		m.insert(std::make_pair(32, 11));
		m.insert(std::make_pair(64, 12));
		m.insert(std::make_pair(1, 13));

		m.erase(m.find(0));
		testAssert(m.size() == 3);
		testAssert(m.find(0) == m.end());
		testAssert(m.find(32) != m.end() && m.find(32)->second == 11);
		testAssert(m.find(64) != m.end() && m.find(64)->second == 12);
		testAssert(m.find(1)  != m.end() && m.find(1)->second == 13);
		m.invariant();

		m.erase(m.find(64));
		testAssert(m.size() == 2);
		testAssert(m.find(64) == m.end());
		testAssert(m.find(32) != m.end() && m.find(32)->second == 11);
		testAssert(m.find(1)  != m.end() && m.find(1)->second == 13);
		m.invariant();
	}

	// Test erase(iterator) where the probe run wraps around the end of the bucket array.  With the identity hash and 32 buckets,
	// keys 31 and 63 hash to bucket 31, so 63 wraps around to bucket 0, and key 0 is displaced to bucket 1.  Erasing 31 should
	// move 63 back to bucket 31 and 0 back to bucket 0.
	{
		HashMap3<int, int, TestIdentityHashFunc> m(/*empty key=*/std::numeric_limits<int>::max());
		m.insert(std::make_pair(31, 10));
		m.insert(std::make_pair(63, 11));
		m.insert(std::make_pair(0, 12));

		m.erase(m.find(31));
		testAssert(m.size() == 2);
		testAssert(m.find(31) == m.end());
		testAssert(m.find(63) != m.end() && m.find(63)->second == 11);
		testAssert(m.find(0)  != m.end() && m.find(0)->second == 12);
		testAssert(m.buckets[31].first == 63);
		testAssert(m.buckets[0].first == 0);
		testAssert(m.empty_policy.isBucketEmpty(&m.buckets[1]));
		m.invariant();
	}

	// Test erase(iterator) with references, so we can check the erased element is destroyed and the others aren't.
	{
		Reference<HashMap3TestClass> test_ob = new HashMap3TestClass();
		{
			HashMap3<int, Reference<HashMap3TestClass> > m(/*empty key=*/std::numeric_limits<int>::max());
			m.insert(std::make_pair(1, test_ob));
			m.insert(std::make_pair(2, test_ob));
			testAssert(test_ob->getRefCount() == 3);

			m.erase(m.find(1));
			testAssert(test_ob->getRefCount() == 2);
			testAssert(m.find(2) != m.end() && m.find(2)->second.ptr() == test_ob.ptr());
		}
		testAssert(test_ob->getRefCount() == 1);
	}

	// Erase every element through begin().
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());
		for(int i=0; i<100; ++i)
			m.insert(std::make_pair(i, 1000 + i));

		size_t num_erased = 0;
		while(!m.empty())
		{
			m.erase(m.begin());
			num_erased++;
			testAssert(m.size() == 100 - num_erased);
		}
		testAssert(num_erased == 100);
		testAssert(m.begin() == m.end());
		for(int i=0; i<100; ++i)
			testAssert(m.find(i) == m.end());
		m.invariant();
	}

	// Test ReferenceValueEmptyPolicy, where empty buckets hold a sentinel Reference value instead of an empty key.
	// A sentinel that got destroyed would decrement the ref count at address 0x1 and crash, and one that got overwritten
	// by assignment would leak, so check ref counts throughout.
	/*{
		typedef HashMap3<int, HashMap3TestClassRef, TestIdentityHashFunc, ReferenceValueEmptyPolicy<int, HashMap3TestClass> > RefValueMap;

		HashMap3TestClassRef test_ob = new HashMap3TestClass();

		// Insert enough items to force some expands, and copy the map.
		{
			RefValueMap m;
			for(int i=0; i<100; ++i)
				m.insert(std::make_pair(i, test_ob));
			testAssert(m.size() == 100);
			testAssert(test_ob->getRefCount() == 101);
			for(int i=0; i<100; ++i)
				testAssert(m.find(i) != m.end() && m.find(i)->second.ptr() == test_ob.ptr());
			testAssert(m.find(100) == m.end());

			// A null Reference is a valid value, distinct from an empty bucket.
			m.insert(std::make_pair(1000, HashMap3TestClassRef()));
			testAssert(m.size() == 101);
			testAssert(m.find(1000) != m.end() && m.find(1000)->second.isNull());

			RefValueMap m2(m);
			testAssert(test_ob->getRefCount() == 201);
			size_t num_iterated = 0;
			for(auto it = m2.begin(); it != m2.end(); ++it)
				num_iterated++;
			testAssert(num_iterated == 101);
		}
		testAssert(test_ob->getRefCount() == 1);

		// Erase with collisions, so that erase() moves items back into the hole.  With the identity hash and 32 buckets,
		// keys 0, 32 and 64 all hash to bucket 0, and key 1 is displaced from bucket 1 to bucket 3.
		{
			RefValueMap m;
			m.insert(std::make_pair(0, test_ob));
			m.insert(std::make_pair(32, test_ob));
			m.insert(std::make_pair(64, HashMap3TestClassRef()));
			m.insert(std::make_pair(1, test_ob));
			testAssert(test_ob->getRefCount() == 4);

			m.erase(0);
			testAssert(m.size() == 3);
			testAssert(test_ob->getRefCount() == 3);
			testAssert(m.find(0) == m.end());
			testAssert(m.find(32) != m.end() && m.find(32)->second.ptr() == test_ob.ptr());
			testAssert(m.find(64) != m.end() && m.find(64)->second.isNull());
			testAssert(m.find(1)  != m.end() && m.find(1)->second.ptr() == test_ob.ptr());
			m.invariant();

			m.clear();
			testAssert(m.empty());
			testAssert(test_ob->getRefCount() == 1);

			// Check the map still works after clear().
			m.insert(std::make_pair(5, test_ob));
			testAssert(m.find(5) != m.end() && m.find(5)->second.ptr() == test_ob.ptr());
			testAssert(test_ob->getRefCount() == 2);
		}
		testAssert(test_ob->getRefCount() == 1);
	}*/

	// Test SentinelValueEmptyPolicy, where empty buckets hold a value that is never stored, so that every key is valid.
	{
		typedef SentinelValueEmptyPolicy<int, size_t> IndexEmptyPolicy;
		typedef HashMap3<int, size_t, TestIdentityHashFunc, IndexEmptyPolicy> IndexMap;
		const IndexEmptyPolicy index_empty_policy(/*empty value=*/std::numeric_limits<size_t>::max());

		// Keys that would be reserved by SentinelKeyEmptyPolicy, and extremes, can all be inserted, found and erased.
		{
			IndexMap m(index_empty_policy);
			const int keys[] = { std::numeric_limits<int>::max(), std::numeric_limits<int>::min(), -1, 0 };
			for(size_t i=0; i<4; ++i)
				testAssert(m.insert(std::make_pair(keys[i], i)).second);
			testAssert(m.size() == 4);
			for(size_t i=0; i<4; ++i)
				testAssert(m.find(keys[i]) != m.end() && m.find(keys[i])->second == i);
			testAssert(m.find(1) == m.end());

			// Inserting an existing key doesn't change its value.
			testAssert(!m.insert(std::make_pair(-1, (size_t)100)).second);
			testAssert(m.find(-1)->second == 2);
			testAssert(m[-1] == 2);

			for(size_t i=0; i<4; ++i)
			{
				m.erase(keys[i]);
				testAssert(m.find(keys[i]) == m.end());
			}
			testAssert(m.empty());
		}

		// Erase with collisions, so that erase() moves items back into the hole.  With the identity hash and 32 buckets,
		// keys 0, 32 and 64 all hash to bucket 0, and key 1 is displaced from bucket 1 to bucket 3.
		{
			IndexMap m(index_empty_policy);
			m.insert(std::make_pair(0, (size_t)10));
			m.insert(std::make_pair(32, (size_t)11));
			m.insert(std::make_pair(64, (size_t)12));
			m.insert(std::make_pair(1, (size_t)13));

			m.erase(0);
			testAssert(m.size() == 3);
			testAssert(m.find(0) == m.end());
			testAssert(m.find(32) != m.end() && m.find(32)->second == 11);
			testAssert(m.find(64) != m.end() && m.find(64)->second == 12);
			testAssert(m.find(1)  != m.end() && m.find(1)->second == 13);
			m.invariant();
		}

		// Insert enough items to force some expands, then check copying, iteration and clear().
		{
			IndexMap m(index_empty_policy);
			for(int i=0; i<1000; ++i)
				m.insert(std::make_pair(i * 7 - 500, (size_t)i)); // Include negative keys.
			testAssert(m.size() == 1000);

			IndexMap m2(m);
			testAssert(m2.size() == 1000);
			size_t num_iterated = 0;
			for(auto it = m2.begin(); it != m2.end(); ++it)
			{
				testAssert(it->first == (int)it->second * 7 - 500);
				num_iterated++;
			}
			testAssert(num_iterated == 1000);

			m.clear();
			testAssert(m.empty() && m.begin() == m.end());
			testAssert(m2.find(-500) != m2.end()); // The copy is independent.

			m.insert(std::make_pair(3, (size_t)4));
			testAssert(m.find(3) != m.end() && m.find(3)->second == 4);
		}

		// Random inserts and erases, checked against a reference set.
		{
			IndexMap m(index_empty_policy);
			std::vector<bool> ref_inserted(1000, false);
			PCG32 rng(1);
			for(int i=0; i<20000; ++i)
			{
				const int x = (int)(rng.unitRandom() * 999.99f) - 500; // In [-500, 500).
				if(rng.unitRandom() < 0.5f)
				{
					testAssert(m.insert(std::make_pair(x, (size_t)(x + 500))).second == !ref_inserted[x + 500]);
					ref_inserted[x + 500] = true;
				}
				else
				{
					m.erase(x);
					ref_inserted[x + 500] = false;
				}

				if(i % 1000 == 0)
				{
					for(int z=0; z<1000; ++z)
					{
						auto res = m.find(z - 500);
						testAssert((res != m.end()) == ref_inserted[z]);
						if(res != m.end())
							testAssert(res->second == (size_t)z);
					}
					m.invariant();
				}
			}
		}
	}

	// Insert and erase a lot of elements a few times
	{
		
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		for(int z=0; z<10; ++z)
		{
			for(int i=0; i<100; ++i)
				m.insert(std::make_pair(i, 1000 + i));

			testAssert(m.size() == 100);

			for(int i=0; i<100; ++i)
				testAssert(m.find(i) != m.end());

			for(int i=0; i<100; ++i)
				m.erase(i);

			testAssert(m.size() == 0);

			for(int i=0; i<100; ++i)
				testAssert(m.find(i) == m.end());
		}
	}


	// Test inserting a (key, value) pair with same key.  Should not change the value in the map.
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		std::pair<HashMap3<int, int>::iterator, bool> res = m.insert(std::make_pair(1, 2));
		testAssert(res.second);
		testAssert(m.find(1) != m.end());
		testAssert(m.find(1)->second == 2);

		// Insert another (key, value) pair with same key.  Should not change the value in the map.
		res = m.insert(std::make_pair(1, 3));
		testAssert(!res.second);
		testAssert(m.find(1) != m.end());
		testAssert(m.find(1)->second == 2);
	}

	// Test constructor with num elems expected
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max(), /*expected num elems=*/1000);
		testAssert(m.empty());

		m.insert(std::make_pair(1, 2));
		testAssert(m.find(1) != m.end());
		testAssert(m.find(1)->second == 2);
	}

	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		testAssert(m.empty());

		std::pair<HashMap3<int, int>::iterator, bool> res = m.insert(std::make_pair(1, 2));
		testAssert(res.first == m.begin());
		testAssert(res.second);

		testAssert(!m.empty());
		testAssert(m.size() == 1);

		res = m.insert(std::make_pair(1, 2)); // Insert same key
		testAssert(res.first == m.begin());
		testAssert(!res.second);

		testAssert(m.size() == 1);

		// Test find()
		HashMap3<int, int>::iterator i = m.find(1);
		testAssert(i->first == 1);
		testAssert(i->second == 2);
		i = m.find(5);
		testAssert(i == m.end());

		testAssert(m[1] == 2);
	}

	// Test clear()
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());
		m.insert(std::make_pair(1, 2));
		m.clear();
		testAssert(m.find(1) == m.end());
		testAssert(m.empty());
	}

	// Test clear() with references - make sure clear() removes the reference value.
	{
		Reference<HashMap3TestClass> test_ob = new HashMap3TestClass();
		testAssert(test_ob->getRefCount() == 1);

		{
			HashMap3<int, Reference<HashMap3TestClass> > m(/*empty key=*/std::numeric_limits<int>::max());
			m.insert(std::make_pair(1, test_ob));
			testAssert(test_ob->getRefCount() == 2);
			m.clear();
			testAssert(test_ob->getRefCount() == 1);
		}
		testAssert(test_ob->getRefCount() == 1);
	}

	// Test iterators
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());
		testAssert(m.begin() == m.begin());
		testAssert(!(m.begin() != m.begin()));
		testAssert(m.begin() == m.end());
		testAssert(m.end() == m.end());
		testAssert(!(m.end() != m.end()));

		m.insert(std::make_pair(1, 2));

		testAssert(m.begin()->first == 1);
		testAssert(m.begin()->second == 2);

		testAssert(m.begin() == m.begin());
		testAssert(!(m.begin() != m.begin()));
		testAssert(m.begin() != m.end());
		testAssert(m.end() == m.end());
		testAssert(!(m.end() != m.end()));
	}

	// Test const iterators
	{
		HashMap3<int, int> non_const_m(/*empty key=*/std::numeric_limits<int>::max());
		const HashMap3<int, int>& m = non_const_m;
		testAssert(m.begin() == m.begin());
		testAssert(!(m.begin() != m.begin()));
		testAssert(m.begin() == m.end());
		testAssert(m.end() == m.end());
		testAssert(!(m.end() != m.end()));

		non_const_m.insert(std::make_pair(1, 2));

		testAssert(m.begin()->first == 1);
		testAssert(m.begin()->second == 2);

		testAssert(m.begin() == m.begin());
		testAssert(!(m.begin() != m.begin()));
		testAssert(m.begin() != m.end());
		testAssert(m.end() == m.end());
		testAssert(!(m.end() != m.end()));
	}


	{
		// Insert lots of values
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		const int N = 10000;
		for(int i=0; i<N; ++i)
		{
			std::pair<HashMap3<int, int>::iterator, bool> res = m.insert(std::make_pair(i, i*2));
			testAssert(*(res.first) == std::make_pair(i, i*2));
			testAssert(res.second);
		}

		testAssert(m.size() == (size_t)N);

		// Check that the key, value pairs are present.
		for(int i=0; i<N; ++i)
		{
			testAssert(m.find(i) != m.end());
			testAssert(m.find(i)->first == i);
			testAssert(m.find(i)->second == i*2);
		}
	}

	// Test iteration with sparse values.
	{
		// Insert lots of values
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		const int N = 10;
		for(int i=0; i<N; ++i)
		{
			m.insert(std::make_pair(i, i*2));
		}

		// Check iterator
		{
			std::vector<bool> seen(N, false);
			for(HashMap3<int, int>::iterator i=m.begin(); i != m.end(); ++i)
			{
				const int key = i->first;
				testAssert(!seen[key]);
				seen[key] = true;
			}

			// Check we have seen all items.
			for(int i=0; i<N; ++i)
				testAssert(seen[i]);
		}

		// Check const_iterator
		{
			std::vector<bool> seen(N, false);
			for(HashMap3<int, int>::const_iterator i=m.begin(); i != m.end(); ++i)
			{
				testAssert(!seen[i->first]);
				seen[i->first] = true;
			}

			// Check we have seen all items.
			for(int i=0; i<N; ++i)
				testAssert(seen[i]);
		}
	}

	// Test iteration with dense values.
	{
		// Insert lots of values
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());

		const int N = 10000;
		for(int i=0; i<N; ++i)
			m.insert(std::make_pair(i, i*2));

		// Check iterator
		{
			std::vector<bool> seen(N, false);
			for(HashMap3<int, int>::iterator i=m.begin(); i != m.end(); ++i)
			{
				testAssert(!seen[i->first]);
				seen[i->first] = true;
			}

			// Check we have seen all items.
			for(int i=0; i<N; ++i)
				testAssert(seen[i]);
		}

		// Check const_iterator
		{
			std::vector<bool> seen(N, false);
			for(HashMap3<int, int>::const_iterator i=m.begin(); i != m.end(); ++i)
			{
				testAssert(!seen[i->first]);
				seen[i->first] = true;
			}

			// Check we have seen all items.
			for(int i=0; i<N; ++i)
				testAssert(seen[i]);
		}
	}


	// Do a stress test with randomly inserted integer keys
	{
		HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());
		const int N = 100000;
		std::vector<bool> ref_inserted(1000, false);
		PCG32 rng(1);
		for(int i=0; i<N; ++i)
		{
			const int x = (int)(rng.unitRandom() * 999.99f);
			assert(x >= 0 && x < 1000);

			std::pair<HashMap3<int, int>::iterator, bool> res = m.insert(std::make_pair(x, x));

			testAssert(res.second == !ref_inserted[x]); // Should only have been inserted if wasn't in there already.
			ref_inserted[x] = true;
		}

		testAssert(m.size() == 1000);
	}


	// Do a stress test with randomly inserted and removed integer keys
	{
		PCG32 rng(1);
		for(int t=0; t<10; ++t)
		{
			HashMap3<int, int> m(/*empty key=*/std::numeric_limits<int>::max());
			const int N = 1 << 16;
			std::vector<bool> ref_inserted(1000, false);

			for(int i=0; i<N; ++i)
			{
				const int x = (int)(rng.unitRandom() * 999.99f);
				assert(x >= 0 && x < 1000);

				if(rng.unitRandom() < 0.5f)
				{
					std::pair<HashMap3<int, int>::iterator, bool> res = m.insert(std::make_pair(x, x));
					const bool was_inserted = res.second;
					testAssert(was_inserted == !ref_inserted[x]); // Should only have been inserted if wasn't in there already.
					ref_inserted[x] = true;
				}
				else
				{
					m.erase(x);
					ref_inserted[x] = false;
				}

				if(i % (1 << 16) == 0)
				{
					// Check lookups are correct
					for(int z=0; z<1000; ++z)
					{
						auto lookup_res = m.find(z);
						const bool is_inserted = lookup_res != m.end();
						testAssert(is_inserted == ref_inserted[z]);
					}

					// Check iteration is correct - set of objects while seen iterating over map is the same as ref_inserted.
					{
						std::vector<bool> seen(1000, false);
						for(auto it = m.begin(); it != m.end(); ++it)
						{
							const int val = it->first;
							testAssert(it->first == it->second);
							testAssert(seen[val] == 0);
							seen[val] = true;
						}
						testAssert(seen == ref_inserted);
					}

					m.invariant();
				}

				if(i % (1 << 20) == 0)
					conPrint("iter " + toString(i) + " / " + toString(N));
			}
		}
	}

	//======================= Test performance ===========================

	//const int N = 2100000;
	////const int N = 34000000;
	//const int NUM_LOOKUPS = N;

	//std::vector<int> sparse_testdata(N); // Values that are mostly unique
	//std::vector<int> dense_testdata(N); // Values that will mostly be duplicated
	//PCG32 rng(1);
	//for(int i=0; i<N; ++i)
	//	sparse_testdata[i] = (int)(rng.unitRandom() * 1.0e8f);
	//for(int i=0; i<N; ++i)
	//	dense_testdata[i] = (int)(rng.unitRandom() * 1000.f);

	//conPrint("\nperf for mostly unique keys");
	//conPrint("-------------------------------------");
	//testHashMap3Perf(sparse_testdata, N, NUM_LOOKUPS, /*do reservation=*/false);

	//conPrint("\nperf for mostly unique keys with size reservation");
	//conPrint("-------------------------------------");
	//testHashMap3Perf(sparse_testdata, N, NUM_LOOKUPS, /*do reservation=*/true);
	//
	//conPrint("");
	//conPrint("\nperf for mostly duplicate keys");
	//conPrint("-------------------------------------");
	//testHashMap3Perf(dense_testdata, N, NUM_LOOKUPS, /*do reservation=*/false);


	conPrint("testHashMap3() done.");
}


#endif // BUILD_TESTS
