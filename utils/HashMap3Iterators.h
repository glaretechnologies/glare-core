/*=====================================================================
HashMapIterators.h
------------------
Copyright Glare Technologies Limited 2022 -
=====================================================================*/
#pragma once


#include "Vector.h"


template <typename Key, typename Value, typename HashFunc, typename EmptyPolicy> class HashMap3;


template <typename Key, typename Value, typename HashFunc, typename EmptyPolicy>
class HashMap3Iterator
{
public:
	HashMap3Iterator(HashMap3<Key, Value, HashFunc, EmptyPolicy>* map_, std::pair<Key, Value>* bucket_)
		: map(map_), bucket(bucket_) {}


	bool operator == (const HashMap3Iterator& other) const
	{
		return bucket == other.bucket;
	}

	bool operator != (const HashMap3Iterator& other) const
	{
		return bucket != other.bucket;
	}

	void operator ++ ()
	{
		// Advance to next non-empty bucket
		do
		{
			bucket++;
		}
		while((bucket < (map->buckets + map->buckets_size)) &&  map->empty_policy.isBucketEmpty(bucket)/*(bucket->first == map->empty_key)*/);
	}

	std::pair<Key, Value>& operator * ()
	{
		return *bucket;
	}
	const std::pair<Key, Value>& operator * () const
	{
		return *bucket;
	}

	std::pair<Key, Value>* operator -> ()
	{
		return bucket;
	}
	const std::pair<Key, Value>* operator -> () const
	{
		return bucket;
	}

	HashMap3<Key, Value, HashFunc, EmptyPolicy>* map;
	std::pair<Key, Value>* bucket;
};


template <typename Key, typename Value, typename HashFunc, typename EmptyPolicy>
class ConstHashMap3Iterator
{
public:
	ConstHashMap3Iterator(const HashMap3<Key, Value, HashFunc, EmptyPolicy>* map_, const std::pair<Key, Value>* bucket_)
		: map(map_), bucket(bucket_) {}

	ConstHashMap3Iterator(const HashMap3Iterator<Key, Value, HashFunc, EmptyPolicy>& it)
		: map(it.map), bucket(it.bucket) {}


	bool operator == (const ConstHashMap3Iterator& other) const
	{
		return bucket == other.bucket;
	}

	bool operator != (const ConstHashMap3Iterator& other) const
	{
		return bucket != other.bucket;
	}

	void operator ++ ()
	{
		// Advance to next non-empty bucket
		do
		{
			bucket++;
		}
		while((bucket < (map->buckets + map->buckets_size)) && map->empty_policy.isBucketEmpty(bucket)/*(bucket->first == map->empty_key)*/);
	}

	const std::pair<Key, Value>& operator * () const
	{
		return *bucket;
	}

	const std::pair<Key, Value>* operator -> () const
	{
		return bucket;
	}

	const HashMap3<Key, Value, HashFunc, EmptyPolicy>* map;
	const std::pair<Key, Value>* bucket;
};
