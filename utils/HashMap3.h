/*=====================================================================
HashMap3.h
----------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#pragma once


#include "HashMap3Iterators.h"
#include "GlareAllocator.h"
#include "Reference.h"
#include "../maths/mathstypes.h"
#include <assert.h>
#include <functional>
#include <type_traits>


#ifdef _WIN32
#pragma warning(push)
#pragma warning(disable:4127) // Disable 'conditional expression is constant' warnings in the if(std::is_pod<Key>::value ...) code below.
#endif


template <typename Key, typename Value>
struct SentinelKeyEmptyPolicy
{
	static_assert(std::is_trivially_copyable<Key>::value);

	static constexpr bool uses_empty_key = true;

	SentinelKeyEmptyPolicy(const Key& empty_key_) : empty_key(empty_key_) {}

	void markBucketEmpty(std::pair<Key, Value>* bucket) const
	{
		::new (&bucket->first) Key(empty_key);
	}

	bool isBucketEmpty(const std::pair<Key, Value>* bucket) const
	{
		return bucket->first == empty_key;
	}

	Key empty_key;
};


template <typename Key, typename Value>
struct SentinelValueEmptyPolicy
{
	static_assert(std::is_trivially_copyable<Value>::value);

	static constexpr bool uses_empty_key = false;

	SentinelValueEmptyPolicy(const Value& empty_value_) : empty_value(empty_value_) {}

	void markBucketEmpty(std::pair<Key, Value>* bucket) const
	{
		::new (&bucket->second) Value(empty_value);
	}

	bool isBucketEmpty(const std::pair<Key, Value>* bucket) const
	{
		return bucket->second == empty_value;
	}

	Value empty_value;
};


/*
Can be used with this code inserted into Reference:
//struct InvalidReferenceTag {};
//Reference(InvalidReferenceTag, T* p) noexcept : ob(p) {} // Doesn't increment p's refcount.  Only for sentinel values that are never destroyed.

// The bucket Value type should be Reference<T>.
template <typename Key, typename T>
struct ReferenceValueEmptyPolicy
{
	static constexpr bool uses_empty_key = false;

	ReferenceValueEmptyPolicy() {}

	void markBucketEmpty(std::pair<Key, Reference<T>>* bucket) const
	{
		::new(&bucket->second) Reference<T>(typename Reference<T>::InvalidReferenceTag(), (T*)0x1);
	}

	bool isBucketEmpty(const std::pair<Key, Reference<T>>* bucket) const
	{
		return bucket->second.ptr() == (T*)0x1;
	}
};*/


/*=====================================================================
HashMap3
--------
A map class using a hash table.
Like the HashMap class, but has a policy object that determines how an 
empty bucket is marked and detected.
=====================================================================*/
template <typename Key, typename Value, typename HashFunc = std::hash<Key>, typename EmptyPolicy = SentinelKeyEmptyPolicy<Key, Value> >
class HashMap3
{
public:

	typedef HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy> iterator;
	typedef ConstHashMap3Iterator<Key, Value, HashFunc, EmptyPolicy> const_iterator;
	typedef std::pair<Key, Value> KeyValuePair;


	// Load factor = 3/4
	static size_t multiplyByMaxLoadFactor(size_t x)
	{
		return x * 3 / 4; // The divide should be optimised into a mul by the compiler.
	}

	static size_t divideByMaxLoadFactor(size_t x)
	{
		return x * 4 / 3; // The divide should be optimised into a mul by the compiler.
	}


	HashMap3(EmptyPolicy empty_policy_ = EmptyPolicy())
	:	buckets((KeyValuePair*)MemAlloc::alignedMalloc(sizeof(KeyValuePair) * 32, alignof(KeyValuePair))),
		buckets_size(32), num_items(0), hash_mask(31), allocator(nullptr), empty_policy(empty_policy_)
	{
		// Initialise buckets
		for(KeyValuePair* elem=buckets; elem<buckets + buckets_size; ++elem)
			empty_policy.markBucketEmpty(elem);
	}

	HashMap3(EmptyPolicy empty_policy_, size_t expected_num_items, glare::Allocator* allocator_ = nullptr)
	:	num_items(0), allocator(allocator_), empty_policy(empty_policy_)
	{
		buckets_size = myMax<size_t>(32ULL, Maths::roundToNextHighestPowerOf2(divideByMaxLoadFactor(expected_num_items)));
		
		if(allocator)
			buckets = (KeyValuePair*)allocator->alloc       (sizeof(KeyValuePair) * buckets_size, alignof(KeyValuePair));
		else
			buckets = (KeyValuePair*)MemAlloc::alignedMalloc(sizeof(KeyValuePair) * buckets_size, alignof(KeyValuePair));

		// Initialise buckets
		for(KeyValuePair* elem=buckets; elem<buckets + buckets_size; ++elem)
			empty_policy.markBucketEmpty(elem);

		hash_mask = buckets_size - 1;
	}

	HashMap3(const HashMap3& other)
	:	empty_policy(other.empty_policy)
	{
		buckets_size = other.buckets_size;
		hash_func = other.hash_func;
		num_items = other.num_items;
		hash_mask = other.hash_mask;
		allocator = nullptr;

		buckets = (KeyValuePair*)MemAlloc::alignedMalloc(sizeof(std::pair<Key, Value>) * buckets_size, alignof(std::pair<Key, Value>));

		for(size_t i=0; i<buckets_size; ++i)
		{
			KeyValuePair*       bucket = buckets       + i;
			KeyValuePair* other_bucket = other.buckets + i;

			if(!empty_policy.isBucketEmpty(other_bucket))
				::new (bucket) KeyValuePair(*other_bucket);
			else
				empty_policy.markBucketEmpty(bucket);
		}
	}

	~HashMap3()
	{
		// Destroy objects
		for(size_t i=0; i<buckets_size; ++i)
			if(!empty_policy.isBucketEmpty(&buckets[i]))
				buckets[i].~KeyValuePair();

		if(allocator)
			allocator->free(buckets);
		else
			MemAlloc::alignedFree(buckets);
	}

	void operator = (const HashMap3& ) = delete;


	iterator begin()
	{
		// Find first bucket with a value in it.
		for(size_t i=0; i<buckets_size; ++i)
			if(!empty_policy.isBucketEmpty(&buckets[i]))
				return iterator(this, &buckets[i]);

		return iterator(this, buckets + buckets_size);
	}

	const_iterator begin() const
	{
		// Find first bucket with a value in it.
		for(size_t i=0; i<buckets_size; ++i)
			if(!empty_policy.isBucketEmpty(&buckets[i]))
				return const_iterator(this, &buckets[i]);

		return const_iterator(this, (std::pair<Key, Value>*)buckets + buckets_size);
	}

	iterator end() { return HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, (std::pair<Key, Value>*)buckets + buckets_size); }
	const_iterator end() const { return ConstHashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, (std::pair<Key, Value>*)buckets + buckets_size); }


	iterator find(const Key& k)
	{
		//assert(k != empty_key);
		size_t bucket_i = hashKey(k);

		// Search for bucket item is in
		while(1)
		{
			if constexpr(EmptyPolicy::uses_empty_key)
			{
				// If we use an empty key to mark an empty bucket, then any inserted key should not be equal to the empty key.
				// (It's a user error to insert using the empty key)
				// So if bucket_i key is equal to the target key, we know this bucket is not empty.  This is faster than calling isBucketEmpty() first.
				if(buckets[bucket_i].first == k)
					return HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, &buckets[bucket_i]); // Found it

				if(empty_policy.isBucketEmpty(&buckets[bucket_i]))
					return end(); // No such key in map.
			}
			else
			{
				// Else need to check if bucket is empty before comparing its key with k.
				if(empty_policy.isBucketEmpty(&buckets[bucket_i]))
					return end(); // No such key in map.

				if(buckets[bucket_i].first == k)
					return HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, &buckets[bucket_i]); // Found it
			}

			// Else advance to next bucket, with wrap-around
			bucket_i = (bucket_i + 1) & hash_mask; // (bucket_i + 1) % buckets.size();
		}
	}

	const_iterator find(const Key& k) const
	{
		//assert(k != empty_key);
		size_t bucket_i = hashKey(k);

		// Search for bucket item is in
		while(1)
		{
			if constexpr(EmptyPolicy::uses_empty_key)
			{
				if(buckets[bucket_i].first == k)
					return ConstHashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, &buckets[bucket_i]); // Found it

				if(empty_policy.isBucketEmpty(&buckets[bucket_i]))
					return end(); // No such key in map.
			}
			else
			{
				if(empty_policy.isBucketEmpty(&buckets[bucket_i]))
					return end(); // No such key in map.

				if(buckets[bucket_i].first == k)
					return ConstHashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, &buckets[bucket_i]); // Found it
			}

			// Else advance to next bucket, with wrap-around
			bucket_i = (bucket_i + 1) & hash_mask; // (bucket_i + 1) % buckets.size();
		}
		return end();
	}


	// The basic idea here is instead of marking bucket i empty immediately, we will scan right, looking for objects that can be moved left to fill the empty slot.
	// See https://en.wikipedia.org/wiki/Open_addressing and https://en.wikipedia.org/w/index.php?title=Hash_table&oldid=95275577
	// This is also pretty much the same algorithm as 'Algorithm R (Deletion with linear probing)' in Section 6.4 of The Art of Computer Programming, Volume 3.
	void erase(iterator it)
	{
		assert((it.map == this) && (it != end()));
		assert(!empty_policy.isBucketEmpty(it.bucket));

		// Bucket i is the bucket we will finally mark as empty.
		size_t i = it.bucket - buckets;

		size_t j = i; // j = current probe index to right of i, i = the current slot we will make empty
		while(1)
		{
			j = (j + 1) & hash_mask;
			if(empty_policy.isBucketEmpty(&buckets[j]))
				break;
			/*
			We are considering whether the item at location j can be moved to location i.
			This is allowed if the natural hash location k of the item is <= i, before modulo.

			Two cases to handle here: case where j does not wrap relative to i (j > i):
			Then acceptable ranges for k (natural hash location of j), such that j can be moved to location i:
			basically k has to be <= i before the modulo.
			
			-------------------------------------
			|   |   |   | a | b | c |   |   |   |
			-------------------------------------
			              i       j
			----------------|       |-----------
			  k <= i                     k > j

			Case where j does wrap relative to i (j < i):
			Then acceptable ranges for k (natural hash location of j), such that j can be moved to location i:
			basically k has to be <= i before the modulo.

			-------------------------------------
			| c | d |   |   |   |   |   | a | b |
			-------------------------------------
			      j                       i
			        |-----------------------|
			          k > j && k <= i

			Note that the natural hash location of an item at j is always <= j (before modulo)
			*/
			const size_t k = hashKey(buckets[j].first); // k = natural hash location of item in bucket j.
			if((j > i) ? (k <= i || k > j) : (k <= i && k > j))
			{
				// Move bucket j contents to bucket i.
				buckets[i] = std::move(buckets[j]);
				i = j;
			}
		}

		// Destroy the bucket
		(&buckets[i])->~KeyValuePair();
		empty_policy.markBucketEmpty(&buckets[i]);

		num_items--;
	}


	void erase(const Key& key)
	{
		//assert(key != empty_key);
		// Search for bucket item is in, or until we get to an empty bucket, which indicates the key is not in the map.
		size_t i = hashKey(key);
		while(1)
		{
			if(empty_policy.isBucketEmpty(&buckets[i]))
				return; // No such key in map.

			if(buckets[i].first == key)
				break;

			// Else advance to next bucket, with wrap-around
			i = (i + 1) & hash_mask;
		}

		erase(HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, buckets + i));
	}


	size_t count(const Key& k) const
	{
		return (find(k) == end()) ? 0 : 1;
	}


	// If key was already in map, returns iterator to existing item and false.
	// If key was not already in map, inserts it, then returns iterator to new item and true.
	std::pair<iterator, bool> insert(const std::pair<Key, Value>& key_val_pair)
	{
#if 1
		checkForExpand(); // Check for expand with the current size.  This does a slightly inaccurate load factor comparison, but it shouldn't matter.

		// Find
		//assert(key_val_pair.first != empty_key);
		size_t bucket_i = hashKey(key_val_pair.first);

		// Search for bucket item is in
		while(1)
		{
			if constexpr(EmptyPolicy::uses_empty_key)
			{
				if(buckets[bucket_i].first == key_val_pair.first)
					return std::make_pair(HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, buckets + bucket_i), /*inserted=*/false); // Already inserted

				if(empty_policy.isBucketEmpty(&buckets[bucket_i]))
				{
					::new (&buckets[bucket_i]) std::pair<Key, Value>(key_val_pair); // Copy construct from key_val_pair
					num_items++;
					return std::make_pair(HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, buckets + bucket_i), /*inserted=*/true);
				}
			}
			else
			{
				if(empty_policy.isBucketEmpty(&buckets[bucket_i]))
				{
					::new (&buckets[bucket_i]) std::pair<Key, Value>(key_val_pair); // Copy construct from key_val_pair
					num_items++;
					return std::make_pair(HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, buckets + bucket_i), /*inserted=*/true);
				}

				if(buckets[bucket_i].first == key_val_pair.first)
					return std::make_pair(HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>(this, buckets + bucket_i), /*inserted=*/false); // Already inserted
			}

			// Else advance to next bucket, with wrap-around
			bucket_i = (bucket_i + 1) & hash_mask;
		}
#else

	doInsert:
		// Find
		assert(key_val_pair.first != empty_key);
		size_t bucket_i = hashKey(key_val_pair.first);

		// Search for bucket item is in
		while(1)
		{
			if(buckets[bucket_i].first == key_val_pair.first)
				return std::make_pair(HashMap3Iterator<Key, Value, HashFunc>(this, buckets/*.begin()*/ + bucket_i), /*inserted=*/false); // Already inserted

			if(buckets[bucket_i].first == empty_key)
			{
				const bool expanded = checkForExpand();
				if(expanded)
					goto doInsert;
				buckets[bucket_i] = key_val_pair;
				num_items++;
				return std::make_pair(HashMap3Iterator<Key, Value, HashFunc>(this, buckets/*.begin()*/ + bucket_i), /*inserted=*/true);
			}

			// Else advance to next bucket, with wrap-around
			bucket_i = (bucket_i + 1) & hash_mask;
		}
#endif
	}

	Value& operator [] (const Key& k)
	{
		//assert(k != empty_key);
		iterator i = find(k);
		if(i == end())
		{
			std::pair<iterator, bool> result = insert(std::make_pair(k, Value()));
			return result.first->second;
		}
		else
		{
			return i->second;
		}
	}


	void clear()
	{
		for(size_t i=0; i<buckets_size; ++i)
		{
			if(!empty_policy.isBucketEmpty(&buckets[i]))
			{
				// Destroy
				buckets[i].~KeyValuePair();

				empty_policy.markBucketEmpty(&buckets[i]);
			}
		}
		num_items = 0;
	}

	void invariant()
	{
		for(size_t i=0; i<buckets_size; ++i)
		{
			if(!empty_policy.isBucketEmpty(&buckets[i]))
			{
				const Key key = buckets[i].first;
				const size_t k = hashKey(key);

				for(size_t z=k; z != i; z = (z + 1) & hash_mask)
				{
					assert(!empty_policy.isBucketEmpty(&buckets[z]));
				}
			}
		}
	}

	bool empty() const { return num_items == 0; }

	size_t size() const { return num_items; }

private:
	size_t hashKey(const Key& k) const
	{
		//return hash_func(k) % buckets.size();
		return hash_func(k) & hash_mask;
	}

	// Returns true if expanded
	bool checkForExpand()
	{
		if(num_items >= multiplyByMaxLoadFactor(buckets_size))
		{
			expand();
			return true;
		}
		else
		{
			return false;
		}
	}


	void expand()
	{
		// Get pointer to old buckets
		std::pair<Key, Value>* const old_buckets = this->buckets;
		const size_t old_buckets_size = this->buckets_size;

		// Allocate new buckets
		this->buckets_size = old_buckets_size * 2;

		if(allocator)
			this->buckets = (KeyValuePair*)allocator->alloc       (sizeof(KeyValuePair) * this->buckets_size, alignof(KeyValuePair));
		else
			this->buckets = (KeyValuePair*)MemAlloc::alignedMalloc(sizeof(KeyValuePair) * this->buckets_size, alignof(KeyValuePair));
		
		// Initialise buckets
		for(size_t i=0; i<buckets_size; ++i)
			empty_policy.markBucketEmpty(&buckets[i]);

		hash_mask = this->buckets_size - 1;

		// Insert items into new buckets
		
		for(size_t b=0; b<old_buckets_size; ++b) // For each old bucket
		{
			if(!empty_policy.isBucketEmpty(&old_buckets[b]))  // If there is an item in the old bucket:
			{
				size_t bucket_i = hashKey(old_buckets[b].first); // Hash key of item to get new bucket index:

				// Search for an empty bucket
				while(1)
				{
					if(empty_policy.isBucketEmpty(&buckets[bucket_i]))  // If bucket is empty:
					{
						::new (&buckets[bucket_i]) KeyValuePair(std::move(old_buckets[b])); // Moving-copy construct item to bucket (move bucket values from old to new bucket).
						break;
					}

					// Else advance to next bucket, with wrap-around
					bucket_i = (bucket_i + 1) & hash_mask; // bucket_i = (bucket_i + 1) % buckets.size();
				}
			}
		}

		// Destroy old bucket data
		for(size_t i=0; i<old_buckets_size; ++i)
			if(!empty_policy.isBucketEmpty(&old_buckets[i]))
				(old_buckets + i)->~KeyValuePair();

		if(allocator)
			allocator->free((void*)old_buckets);
		else
			MemAlloc::alignedFree((std::pair<Key, Value>*)old_buckets);
	}

public:
	std::pair<Key, Value>* buckets; // Elements
	size_t buckets_size;
	HashFunc hash_func;
	glare::Allocator* allocator;
private:
	size_t num_items;
	size_t hash_mask;
public:
	EmptyPolicy empty_policy;
};


void testHashMap3();


#ifdef _WIN32
#pragma warning(pop)
#endif
