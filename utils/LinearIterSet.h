/*=====================================================================
LinearIterSet.h
---------------
Copyright Glare Technologies Limited 2023 -
=====================================================================*/
#pragma once


#include "HashMap3.h"
#include "Vector.h"


/*=====================================================================
LinearIterSet
-------------
A set with fast iteration over values provided by a vector.

To iterate over values, use begin() and end() or access the vector directly.

Similar to FastIterMap.
=====================================================================*/
namespace glare
{


template <class T, class THasher>
class LinearIterSet
{
public:
	LinearIterSet() : map(SentinelValueEmptyPolicy<T, size_t>(/*empty value=*/std::numeric_limits<size_t>::max())) {}

	~LinearIterSet() {}

	void clear()
	{
		vector.clear();
		map.clear();
	}

	// Returns true if inserted, false otherwise.
	bool insert(const T& elem)
	{
		const size_t index = vector.size();
		const auto res = map.insert(std::make_pair(elem, index));
		if(res.second) // If newly inserted:
		{
			vector.push_back(elem);
			invariant();
			return true;
		}
		else
			return false;
	}

	// Returns num elements removed (1 if removed, 0 otherwise)
	size_t erase(const T& elem)
	{
		auto res = map.find(elem);
		if(res != map.end())
		{
			// Conceptually swap the item at vector[index] with the back element of the vector, then remove the back element of the vector.
			const size_t index = res->second;
			const size_t back_index = vector.size() - 1;
			if(index != back_index) // No swap to do if the item is already at the back
			{
				vector[index] = std::move(vector[back_index]);
				map[vector[index]] = index; // Update map to index new location for the item
			}

			map.erase(res); // The iterator res should still be valid, since the map[back_elem] update above is updating an existing entry, so shouldn't re-hash.
			vector.pop_back();
			invariant();
			return 1;
		}
		else
		{
			invariant();
			return 0;
		}
	}

	typename js::Vector<T, 16>::iterator begin() { return vector.begin(); }
	typename js::Vector<T, 16>::iterator end()   { return vector.end(); }

	typename js::Vector<T, 16>::const_iterator begin() const { return vector.begin(); }
	typename js::Vector<T, 16>::const_iterator end()   const { return vector.end(); }

	size_t size() const { return map.size(); }

	bool empty() const { return map.empty(); }

	bool contains(const T& elem) const { return map.find(elem) != map.end(); }

	void invariant()
	{
#ifndef NDEBUG
		assert(map.size() == vector.size());
		for(auto it = map.begin(); it != map.end(); ++it)
		{
			const size_t index = it->second;
			assert(index < vector.size());
			assert(vector[index] == it->first);
		}
#endif
	}


	HashMap3<T, size_t, THasher, SentinelValueEmptyPolicy<T, size_t> > map;
	js::Vector<T, 16> vector;
};


void testLinearIterSet();


} // end namespace glare
