#pragma once

//project headers:
#include "Concurrency.h"
#include "HashMaps.h"
#include "PlatformSpecific.h"

//system headers:
#include <bit>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

//if STRING_INTERN_POOL_VALIDATION is defined, it will validate
//every string reference, at the cost of performance
//if DISABLE_SHORT_STRING_INLINING is defined, it will not
//inline short strings to make debugging string values easier

class StringInternStringData
{
public:
	inline StringInternStringData()
		: refCount(0), stringData()
	{}

	//forwarding constructor – works for std::string, std::string_view
	template<class T, class = std::enable_if_t<std::is_constructible_v<std::string, std::decay_t<T>>>>
		StringInternStringData(T &&s)
		: refCount(1), stringData(std::forward<T>(s))
	{}

	//constructor for const char*, char array, etc.
	template<std::size_t N>
	StringInternStringData(const char(&s)[N])
		: refCount(1), stringData(s)
	{}

#if defined(MULTITHREAD_SUPPORT)
	std::atomic<size_t> refCount;
#else
	size_t refCount;
#endif

	std::string stringData;
};

template<class PointerType>
class PointerWithShortInlineString
{
	//data offset in bytes for potential inline strings
	//for little‑endian, use bytes 1‑7
	//big‑endian, use bytes 0‑6
	static constexpr size_t dataOffset = std::endian::native == std::endian::little ? 1 : 0;

	//layout masks
	static constexpr uint64_t inlineMask = 1;
	static constexpr uint64_t lengthMask = 0xFE;
	static constexpr uint64_t lengthShift = 1;
#ifdef DISABLE_SHORT_STRING_INLINING
	static constexpr size_t inlineCapacity = 0;
#else
	static constexpr size_t inlineCapacity = 7;
#endif

public:

	constexpr PointerWithShortInlineString() noexcept
		: pointerOrShortString(nullptr)
	{	}

	constexpr PointerWithShortInlineString(PointerWithShortInlineString &) noexcept = default;
	constexpr PointerWithShortInlineString(const PointerWithShortInlineString &) noexcept = default;
	constexpr PointerWithShortInlineString(PointerWithShortInlineString &&) noexcept = default;
	constexpr PointerWithShortInlineString &operator=(const PointerWithShortInlineString &) noexcept = default;
	constexpr PointerWithShortInlineString &operator=(PointerWithShortInlineString &&) noexcept = default;

	inline PointerWithShortInlineString(PointerType p) noexcept
	{
		AssignPointer(p);
	}

	inline PointerWithShortInlineString(std::string &s) noexcept
	{
		AssignString(s);
	}

	inline PointerWithShortInlineString(std::string_view s) noexcept
	{
		AssignStringView(s);
	}

	inline PointerWithShortInlineString &operator=(PointerType p) noexcept
	{
		AssignPointer(p);
		return *this;
	}

	//assumes CanFitString has been called and returns true
	inline PointerWithShortInlineString &operator=(std::string &s) noexcept
	{
		AssignString(s);
		return *this;
	}

	//assumes CanFitString has been called and returns true
	inline PointerWithShortInlineString &operator=(std::string_view &s) noexcept
	{
		AssignStringView(s);
		return *this;
	}

	inline bool operator==(const PointerWithShortInlineString &other) const noexcept
	{
		return pointerOrShortString == other.pointerOrShortString;
	}

	inline bool operator==(const PointerType other) const noexcept
	{
		return pointerOrShortString == other;
	}

	inline bool operator!=(const PointerWithShortInlineString other) const noexcept
	{
		return pointerOrShortString != other.pointerOrShortString;
	}

	inline bool operator!=(const PointerType other) const noexcept
	{
		return pointerOrShortString != other;
	}

	inline void AssignPointer(PointerType p) noexcept
	{
		pointerOrShortString = p;
	}

	//assumes CanFitString has been called and returns true
	inline void AssignString(std::string &s) noexcept
	{
		uint64_t result = inlineMask;
		result |= (static_cast<uint64_t>(s.size()) << lengthShift) & lengthMask;

		//copy characters into the selected byte range
		std::memcpy(reinterpret_cast<std::uint8_t *>(&result) + dataOffset, s.data(), s.size());

		pointerOrShortString = reinterpret_cast<PointerType>(result);
	}

	//assumes CanFitString has been called and returns true
	inline void AssignStringView(std::string_view s) noexcept
	{
		uint64_t result = inlineMask;
		result |= (static_cast<uint64_t>(s.size()) << lengthShift) & lengthMask;

		//copy characters into the selected byte range
		std::memcpy(reinterpret_cast<std::uint8_t *>(&result) + dataOffset, s.data(), s.size());

		pointerOrShortString = reinterpret_cast<PointerType>(result);
	}

	static constexpr bool CanFitString(std::string &s)
	{
		return s.size() <= inlineCapacity;
	}

	static constexpr bool CanFitString(std::string_view s)
	{
		return s.size() <= inlineCapacity;
	}

	//returns true if it is an inline string (short enough and not null)
	inline bool IsInlineString() const noexcept
	{
		//make sure bit is not set
		return (reinterpret_cast<uint64_t>(pointerOrShortString) & inlineMask) != 0;
	}

	inline size_t InlineStringLength() const noexcept
	{
		return static_cast<size_t>((reinterpret_cast<uint64_t>(pointerOrShortString) & lengthMask) >> lengthShift);
	}

	//assumes IsInlineString() has been called and returns false
	inline PointerType GetPointer() const noexcept
	{
		return pointerOrShortString;
	}

	//assumes IsInlineString() has been called and returned true
	inline std::string GetString() const noexcept
	{
		const char *ptr = reinterpret_cast<const char *>(&pointerOrShortString) + dataOffset;
		return std::string(ptr, InlineStringLength());
	}

	//assumes IsInlineString() has been called and returned true
	inline std::string_view GetStringView() const noexcept
	{
		const char *ptr = reinterpret_cast<const char *>(&pointerOrShortString) + dataOffset;
		return std::string_view(ptr, InlineStringLength());
	}

	PointerType pointerOrShortString;
};

//add hashing for PointerWithShortInlineString
namespace std
{
	template<class PointerType> struct hash<PointerWithShortInlineString<PointerType>>
	{
		size_t operator()(const PointerWithShortInlineString<PointerType> &v) const noexcept
		{
			//hash the raw bits (or mask off inlineMask if you prefer)
			return std::hash<PointerType>{}(v.pointerOrShortString);
		}
	};
}

class StringInternPool;
extern StringInternPool string_intern_pool;

//manages all strings so they can be referred and compared easily by integers, across threads
//depends on a method defined outside of this class, StringInternPool::InitializeStaticStrings()
// to set up all internal strings; see the function's declaration for details
//additionally StringInternPool string_intern_pool; should be defined elsewhere
// if a global intern pool is desired
class StringInternPool
{
public:
	using StringID = PointerWithShortInlineString<StringInternStringData *>;

	inline StringInternPool()
	{
		InitializeStaticStrings();
		numUniqueStaticStrings = stringToID.size();
	}

	//translates the id to a string, empty string if it does not exist
	//note that the reference is only valid as long as the string id is valid; if a string is needed
	//after a reference is destroyed, the caller must make a copy first
	inline std::string GetStringFromID(StringID id)
	{
		if(id == NOT_A_STRING_ID)
			return EMPTY_STRING;

		if(id.IsInlineString())
			return id.GetString();

	#ifdef STRING_INTERN_POOL_VALIDATION
		ValidateStringIdExistence(id);
	#endif

		auto sd_ptr = id.GetPointer();
		return sd_ptr->stringData;
	}

	//translates the id to a std::string_view, empty string if it does not exist
	//note that the reference is only valid as long as the string id is valid; if a string is needed
	//after a reference is destroyed, the caller must make a copy first
	//the id MUST be passed by reference because otherwise it will make a copy
	//of the id on the stack which will then be invalid when returned
	inline const std::string_view GetStringViewFromID(const StringID &id)
	{
		if(id == NOT_A_STRING_ID)
			return std::string_view(EMPTY_STRING);

		if(id.IsInlineString())
			return id.GetStringView();

	#ifdef STRING_INTERN_POOL_VALIDATION
		ValidateStringIdExistence(id);
	#endif

		auto sd_ptr = id.GetPointer();
		return std::string_view(sd_ptr->stringData.data(), sd_ptr->stringData.size());
	}

	//translates the string to the corresponding ID, 0 is the empty string, maximum value of size_t means it does not exist
	inline StringID GetIDFromString(const std::string &str)
	{
		if(StringID::CanFitString(str))
			return StringID(str);

		auto id_iter = stringToID.find(str);
		if(id_iter == stringToID.end())
			return NOT_A_STRING_ID;

		StringID id = id_iter->second.get();
	#ifdef STRING_INTERN_POOL_VALIDATION
		ValidateStringIdExistenceUnderLock(id);
	#endif
		return id;
	}

	//makes a new reference to the string specified, returning the ID
	inline StringID CreateStringReference(const std::string &str)
	{
		if(StringID::CanFitString(str))
			return StringID(str);

		//try to insert it as a new string
		auto inserted = stringToID.emplace(str, nullptr);
		if(inserted.second)
		{
			inserted.first->second = std::make_unique<StringInternStringData>(str);
		}
		else
		{
		#if defined(MULTITHREAD_SUPPORT)
			auto &sd_owner = inserted.first->second;
			if(sd_owner->refCount.fetch_add(1, std::memory_order_relaxed) == 0)
			{
				//the previous count was zero, so another thread destroyed the last reference, exclusively owns
				// that string data, and will free it; undo the increment so the string data still reads as
				// unreferenced if the allocation below fails, then give the entry fresh string data
				sd_owner->refCount.store(0, std::memory_order_relaxed);
				auto replacement = std::make_unique<StringInternStringData>(str);
				(void)sd_owner.release();
				sd_owner = std::move(replacement);
			}
		#else
			inserted.first->second->refCount++;
		#endif
		}

		StringID id(inserted.first->second.get());
	#ifdef STRING_INTERN_POOL_VALIDATION
		ValidateStringIdExistenceUnderLock(id);
	#endif
		return id;
	}

	//makes a new reference to the string specified, returning the ID
	inline StringID CreateStringReference(const std::string_view str)
	{
		if(StringID::CanFitString(str))
			return StringID(str);

		//try to insert it as a new string
		//make a copy which will be forwarded
		auto inserted = stringToID.emplace(std::string(str), nullptr);
		if(inserted.second)
		{
			inserted.first->second = std::make_unique<StringInternStringData>(str);
		}
		else
		{
		#if defined(MULTITHREAD_SUPPORT)
			auto &sd_owner = inserted.first->second;
			if(sd_owner->refCount.fetch_add(1, std::memory_order_relaxed) == 0)
			{
				//the previous count was zero, so another thread destroyed the last reference, exclusively owns
				// that string data, and will free it; undo the increment so the string data still reads as
				// unreferenced if the allocation below fails, then give the entry fresh string data
				sd_owner->refCount.store(0, std::memory_order_relaxed);
				auto replacement = std::make_unique<StringInternStringData>(str);
				(void)sd_owner.release();
				sd_owner = std::move(replacement);
			}
		#else
			inserted.first->second->refCount++;
		#endif
		}

		StringID id(inserted.first->second.get());
	#ifdef STRING_INTERN_POOL_VALIDATION
		ValidateStringIdExistenceUnderLock(id);
	#endif
		return id;
	}

	//makes a new reference to the string id specified, returning the id passed in
	//note that this assumes that the caller guarantees that the id will exist for the duration of this call
	inline StringID CreateStringReference(StringID id)
	{
		if(id == NOT_A_STRING_ID)
			return NOT_A_STRING_ID;

		//only refcount if not inline
		if(!id.IsInlineString())
		{
		#ifdef STRING_INTERN_POOL_VALIDATION
			ValidateStringIdExistence(id);
		#endif

			auto sd_ptr = id.GetPointer();
		#if defined(MULTITHREAD_SUPPORT)
			sd_ptr->refCount.fetch_add(1, std::memory_order_acquire);
		#else
			sd_ptr->refCount++;
		#endif
		}

		return id;
	}

	//creates new references from the references container and function
	//note that this assumes that the caller guarantees that the ids will exist for the duration of this call
	template<typename ReferencesContainer,
		typename GetStringIdFunction = StringID(StringID)>
	inline void CreateStringReferences(ReferencesContainer &references_container,
		GetStringIdFunction get_string_id = [](auto sid) { return sid;  })
	{
		for(auto r : references_container)
		{
			StringID id = get_string_id(r);
			if(id != NOT_A_STRING_ID && !id.IsInlineString())
			{
			#ifdef STRING_INTERN_POOL_VALIDATION
				ValidateStringIdExistence(id);
			#endif

				auto sd_ptr = id.GetPointer();
			#if defined(MULTITHREAD_SUPPORT)
				sd_ptr->refCount.fetch_add(1, std::memory_order_acquire);
			#else
				sd_ptr->refCount++;
			#endif
			}
		}
	}

	//creates additional_reference_count new references from the references container and function
	// specialized for size_t indexed containers, where the index is desired
	//note that this assumes that the caller guarantees that the ids will exist for the duration of this call
	template<typename ReferencesContainer,
		typename GetStringIdFunction = StringID(StringID)>
	inline void CreateMultipleStringReferences(ReferencesContainer &references_container,
		size_t additional_reference_count,
		GetStringIdFunction get_string_id = [](auto sid) { return sid;  })
	{
		for(auto r : references_container)
		{
			StringID id = get_string_id(r);
			if(id != NOT_A_STRING_ID && !id.IsInlineString())
			{
			#ifdef STRING_INTERN_POOL_VALIDATION
				ValidateStringIdExistence(id);
			#endif

				auto sd_ptr = id.GetPointer();
			#if defined(MULTITHREAD_SUPPORT)
				sd_ptr->refCount.fetch_add(additional_reference_count, std::memory_order_acquire);
			#else
				sd_ptr->refCount += additional_reference_count;
			#endif
			}
		}
	}

	//creates new references from the references container and function
	// specialized for size_t indexed containers, where the index is desired
	//note that this assumes that the caller guarantees that the ids will exist for the duration of this call
	template<typename ReferencesContainer,
		typename GetStringIdFunction = StringID(StringID)>
	inline void CreateStringReferencesByIndex(ReferencesContainer &references_container,
		GetStringIdFunction get_string_id = [](auto sid) { return sid;  })
	{
		for(size_t i = 0; i < references_container.size(); i++)
		{
			StringID id = get_string_id(references_container[i], i);
			if(id != NOT_A_STRING_ID && !id.IsInlineString())
			{
			#ifdef STRING_INTERN_POOL_VALIDATION
				ValidateStringIdExistence(id);
			#endif

				auto sd_ptr = id.GetPointer();
			#if defined(MULTITHREAD_SUPPORT)
				sd_ptr->refCount.fetch_add(1, std::memory_order_acquire);
			#else
				sd_ptr->refCount++;
			#endif
			}
		}
	}

	//removes a reference to the string specified by the ID
	inline void DestroyStringReference(StringID id)
	{
		if(id == NOT_A_STRING_ID || id.IsInlineString())
			return;

	#ifdef STRING_INTERN_POOL_VALIDATION
		ValidateStringIdExistence(id);
	#endif

		auto sd_ptr = id.GetPointer();
	#if defined(MULTITHREAD_SUPPORT)
		if(sd_ptr->refCount.fetch_sub(1, std::memory_order_acq_rel) > 1)
			return;

		auto iterator_with_lock = stringToID.find(sd_ptr->stringData);
		if(!(iterator_with_lock == stringToID.end()) && iterator_with_lock->second.get() == sd_ptr)
		{
			//the map still owns sd_ptr, so erasing the entry frees it
			stringToID.erase(iterator_with_lock);
			return;
		}

		//a concurrent create by string found the count at zero and replaced the entry, handing ownership of
		// sd_ptr to this thread; the replacement entry may itself have been erased since
		delete sd_ptr;
	#else
		//remove any that aren't the last reference
		size_t ref_count = sd_ptr->refCount--;
		if(ref_count > 1)
			return;

		stringToID.erase(sd_ptr->stringData);
	#endif
	}

	//creates new references from the references container and function
	template<typename ReferencesContainer,
		typename GetStringIdFunction = StringID(StringID)>
	inline void DestroyStringReferences(ReferencesContainer &references_container,
		GetStringIdFunction get_string_id = [](auto sid) { return sid;  })
	{
		for(auto r : references_container)
			DestroyStringReference(get_string_id(r));
	}

	//returns the number of strings that are still allocated
	//even when "empty" it will still return 2 since the NOT_A_STRING_ID and emptyStringId take up slots
	inline size_t GetNumStringsInUse()
	{
		return stringToID.size();
	}

	//returns the number of strings that are still in use
	inline size_t GetNumDynamicStringsInUse()
	{
		return stringToID.size() - numUniqueStaticStrings;
	}

	//returns a vector of all the strings still in use.  Intended for debugging.
	inline std::vector<std::pair<std::string, size_t>> GetDynamicStringsInUse()
	{
		std::vector<std::pair<std::string, size_t>> in_use;
		for(auto &[str, sisd] : stringToID)
		{
			StringID sid(sisd.get());
			if(staticStringIDToIndex.find(sid) == end(staticStringIDToIndex))
				in_use.emplace_back(str, sisd->refCount);
		}

		return in_use;
	}

	//validates the string id, throwing an assert if it is not valid
	inline void ValidateStringIdExistence(StringID sid)
	{
		ValidateStringIdExistenceUnderLock(sid);
	}

protected:

	//validates the string id, throwing an assert if it is not valid
	//requires being under a lock
	inline void ValidateStringIdExistenceUnderLock(StringID sid)
	{
		if(sid == NOT_A_STRING_ID || sid.IsInlineString())
			return;

	#if defined(MULTITHREAD_SUPPORT)
		auto found = stringToID.FindUnderLock(sid.GetPointer()->stringData);
	#else
		auto found = stringToID.find(sid.GetPointer()->stringData);
	#endif
		if(found == end(stringToID)) [[unlikely]]
		{
			AmlgAssert(false);
			return;
		}

		StringID found_sid = found->second.get();
		if(sid != found_sid) [[unlikely]]
		{
			AmlgAssert(false);
		}
	}

	//must be defined outside of this class and initialize all static strings
	void InitializeStaticStrings();

	//mapping from string to ID (index of idToRefCountAndString)
#if defined(MULTITHREAD_SUPPORT)
	ConcurrentFastHashMap<std::string, std::unique_ptr<StringInternStringData>> stringToID;
#else
	FastHashMap<std::string, std::unique_ptr<StringInternStringData>> stringToID;
#endif

	size_t numUniqueStaticStrings;

public:
	//indicates that it is not a string, like NaN or null
	inline static constexpr StringID NOT_A_STRING_ID = StringID();
	StringID emptyStringId = StringID("");
	inline static const std::string EMPTY_STRING = std::string("");

	//data structures for static strings
	std::vector<StringInternPool::StringID> staticStringsIndexToStringID;
	FastHashMap<StringInternPool::StringID, size_t> staticStringIDToIndex;
};

//A reference to a string
//maintains reference counts and will clear upon destruction
class StringRef
{
public:
	inline StringRef()
		: id(StringInternPool::NOT_A_STRING_ID)
	{}

	inline StringRef(StringInternPool::StringID sid)
	{
	#ifdef STRING_INTERN_POOL_VALIDATION
		string_intern_pool.ValidateStringIdExistence(sid);
	#endif
		id = string_intern_pool.CreateStringReference(sid);
	}

	inline StringRef(std::string &str)
	{
		id = string_intern_pool.CreateStringReference(str);
	#ifdef STRING_INTERN_POOL_VALIDATION
		string_intern_pool.ValidateStringIdExistence(id);
	#endif
	}

	//copy constructor
	inline StringRef(const StringRef &sir)
	{
		id = string_intern_pool.CreateStringReference(sir.id);
	#ifdef STRING_INTERN_POOL_VALIDATION
		string_intern_pool.ValidateStringIdExistence(id);
	#endif
	}

	inline StringRef(StringRef &sir)
	{
		id = string_intern_pool.CreateStringReference(sir.id);
	#ifdef STRING_INTERN_POOL_VALIDATION
		string_intern_pool.ValidateStringIdExistence(id);
	#endif
	}

	//move constructor
	inline StringRef(StringRef &&sir)
	{
		id = sir.id;
	#ifdef STRING_INTERN_POOL_VALIDATION
		string_intern_pool.ValidateStringIdExistence(id);
	#endif
		sir.id = nullptr;
	}

	inline ~StringRef()
	{
		string_intern_pool.DestroyStringReference(id);
	}

	inline void Clear()
	{
		string_intern_pool.DestroyStringReference(id);
		id = StringInternPool::NOT_A_STRING_ID;
	}

	//easy-to-read way of creating an empty string
	inline static StringRef EmptyString()
	{
		return StringRef();
	}

	//assign another string reference
	inline StringRef &operator=(const StringRef &sir)
	{
		if(id != sir.id)
		{
			string_intern_pool.DestroyStringReference(id);
			id = string_intern_pool.CreateStringReference(sir.id);
		#ifdef STRING_INTERN_POOL_VALIDATION
			string_intern_pool.ValidateStringIdExistence(id);
		#endif
		}
		return *this;
	}

	//move assignment
	inline StringRef &operator=(StringRef &&sir) noexcept
	{
		if(this != &sir)
		{
			//release current reference and take result from source
			string_intern_pool.DestroyStringReference(id);
			id = sir.id;
			sir.id = StringInternPool::NOT_A_STRING_ID;
		}
		return *this;
	}


	//allow being able to use as a string
	inline operator const std::string()
	{
		return string_intern_pool.GetStringFromID(id);
	}

	//allow being able to use as a string id
	//only allow via reference so an extra copy isn't created which could
	//invalidate a string_view
	inline operator StringInternPool::StringID &()
	{
		return id;
	}

	inline bool operator==(const StringInternPool::StringID &other) const noexcept
	{
		return id == other;
	}

	inline bool operator!=(const StringInternPool::StringID &other) const noexcept
	{
		return id != other;
	}

	//call this to set the id and create a reference
	inline void SetIDAndCreateReference(StringInternPool::StringID sid)
	{
	#ifdef STRING_INTERN_POOL_VALIDATION
		string_intern_pool.ValidateStringIdExistence(sid);
	#endif

		//if changing id, need to delete previous
		if(id != sid)
			string_intern_pool.DestroyStringReference(id);

		if(id != sid)
		{
			id = sid;
			string_intern_pool.CreateStringReference(id);
		}
	}

	//only call this when the sid already has a reference and this is being used to manage it
	inline void SetIDWithReferenceHandoff(StringInternPool::StringID sid)
	{
	#ifdef STRING_INTERN_POOL_VALIDATION
		string_intern_pool.ValidateStringIdExistence(sid);
	#endif

		//if the ids are different, then need to delete old
		//if the ids are the same, then have a duplicate reference, so need to delete one
		//so delete a reference either way
		string_intern_pool.DestroyStringReference(id);

		id = sid;
	}

private:

	StringInternPool::StringID id;
};

inline int StringNaturalCompare(StringInternPool::StringID a, StringInternPool::StringID b)
{
	return StringManipulation::StringNaturalCompare(
		string_intern_pool.GetStringViewFromID(a), string_intern_pool.GetStringViewFromID(b));
}

inline bool StringIDNaturalCompareSort(StringInternPool::StringID a, StringInternPool::StringID b)
{
	int comp = StringManipulation::StringNaturalCompare(
		string_intern_pool.GetStringViewFromID(a), string_intern_pool.GetStringViewFromID(b));
	return comp < 0;
}

inline bool StringIDNaturalCompareSortReverse(StringInternPool::StringID a, StringInternPool::StringID b)
{
	int comp = StringNaturalCompare(a, b);
	return comp > 0;
}
