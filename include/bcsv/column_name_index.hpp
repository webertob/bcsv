#pragma once
/**
 * @file column_name_index.hpp
 * @brief ColumnNameIndex template implementation.
 */


#include "column_name_index.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <tuple>
#include <unordered_map>

namespace bcsv {

    // ============================================================================
    // Internal helper structure for parsing and managing column name suffixes
    // ============================================================================
    
    /**
     * @brief Helper structure for parsing column names into (basename, suffix) pairs.
     * 
     * Examples:
     * - "col" -> ("col", 0)
     * - "col.5" -> ("col", 5)
     * - "col.1.2" -> ("col.1", 2)  // Only last numeric suffix is parsed
     * 
     * Optimized for performance:
     * - Single backwards pass for parsing
     * - Manual integer parsing (faster than std::stoi)
     * - Minimal string allocations
     */
    template<size_t Capacity>
    struct ParsedName {
        std::string basename;
        uint64_t suffix = 0;
        
        /**
         * @brief Parse a name into (basename, suffix) pair.
         * Scans backwards to find the last dot followed by digits.
         * Numeric suffixes are parsed as uint64_t and saturate on overflow.
         */
        static ParsedName parse(const std::string& name) {
            if (name.empty()) {
                return {name, 0};
            }
            
            const char* data = name.data();
            size_t len = name.length();
            size_t digitStart = len;
            
            // Find trailing digits by scanning backwards
            while (digitStart > 0 && data[digitStart - 1] >= '0' && data[digitStart - 1] <= '9') {
                --digitStart;
            }
            
            // Check if we have a dot before the digits: "basename.digits"
            if (digitStart > 0 && digitStart < len && data[digitStart - 1] == '.') {
                size_t dotPos = digitStart - 1;
                
                // Parse suffix manually with saturation (no signed overflow)
                uint64_t suffix = 0;
                for (size_t i = digitStart; i < len; ++i) {
                    const uint64_t digit = static_cast<uint64_t>(data[i] - '0');
                    if (suffix > (std::numeric_limits<uint64_t>::max() - digit) / 10) {
                        suffix = std::numeric_limits<uint64_t>::max();
                        break;
                    }
                    suffix = suffix * 10 + digit;
                }
                
                return {name.substr(0, dotPos), suffix};
            }
            
            return {name, 0};
        }
        
        /**
         * @brief Reconstruct full name from (basename, suffix).
         * Caps the result at MAX_STRING_LENGTH bytes.
         */
        std::string toString() const {
            if (suffix == 0) {
                return basename.size() > MAX_STRING_LENGTH
                     ? basename.substr(0, MAX_STRING_LENGTH) : basename;
            }
            const std::string suffixStr = std::to_string(suffix);
            const size_t tailLen = suffixStr.size() + 1; // '.' + digits
            const size_t maxBase = (MAX_STRING_LENGTH > tailLen)
                                 ? MAX_STRING_LENGTH - tailLen : 0;
            const size_t baseLen = std::min(basename.size(), maxBase);
            std::string result;
            result.reserve(baseLen + tailLen);
            result.append(basename.data(), baseLen);
            result += '.';
            result += suffixStr;
            return result;
        }
        
        bool operator==(const ParsedName& other) const {
            return basename == other.basename && suffix == other.suffix;
        }
    };

    // ============================================================================
    // ColumnNameIndex Implementation
    // ============================================================================
    
    /**
     * @brief Build the column name index with conflict resolution.
     * 
     * 1. Normalize each name and resolve duplicates in column order (hash map)
     * 2. Write the resolved names back to the input container
     * 3. Sort the (name, column) entries for binary-search lookups
     *
     * Performance: O(n log n) from the final sort; duplicate resolution is O(n)
     * on average, also when every column has the same name.
     */
    template<size_t Capacity>
    inline void ColumnNameIndex<Capacity>::build(ContainerType<std::string>& columnNames) {
        const size_t n = columnNames.size();
        if constexpr (!IS_FIXED_SIZE) {
            data_.resize(n);
        }

        // Resolve names in original column order: the first occurrence keeps its
        // name, a duplicate of "base[.k]" gets the smallest free suffix above k.
        // `next` maps every used name to the next suffix worth trying after it
        // (0: just the one that follows). Each search writes its result back to
        // all names it stepped over, so runs of used suffixes are skipped at once
        // and the whole build stays linear (average) however many duplicates
        // there are. Generated names stay capped at MAX_STRING_LENGTH bytes.
        std::vector<std::string> resolved;
        resolved.reserve(n);
        std::unordered_map<std::string, uint64_t> next;
        next.reserve(n + 1);
        const auto following = [](uint64_t suffix) {
            return suffix == std::numeric_limits<uint64_t>::max() ? uint64_t{1} : suffix + 1;
        };

        std::vector<uint64_t*> path;    // values in `next` (stable: node-based map)
        for (size_t i = 0; i < n; ++i) {
            std::string candidate = columnNames[i];
            normalizeName(i, candidate);

            auto [slot, isNew] = next.try_emplace(candidate, 0);
            if (isNew) {
                resolved.push_back(std::move(candidate));
                continue;
            }

            auto name = ParsedName<Capacity>::parse(candidate);
            std::string unique;
            path.clear();
            while (!isNew) {
                path.push_back(&slot->second);
                name.suffix = slot->second != 0 ? slot->second : following(name.suffix);
                unique = name.toString();
                std::tie(slot, isNew) = next.try_emplace(unique, 0);
            }
            for (uint64_t* p : path) {
                *p = following(name.suffix);
            }
            resolved.push_back(std::move(unique));
        }

        // Synchronize the resolved names back to the input container.
        for (size_t i = 0; i < n; ++i) {
            columnNames[i] = resolved[i];
            data_[i] = Entry{std::move(resolved[i]), i};
        }

        // Names are unique, so sorting by (name, column_index) keeps the flat
        // map invariant for binary-search lookups.
        std::sort(data_.begin(), data_.end(), Comparator());
    }

    /* Clears std::vector and resets Array to default names*/
    template<size_t Capacity>
    inline void ColumnNameIndex<Capacity>::clear() {
        if constexpr (IS_FIXED_SIZE) {
            for(size_t i = 0; i < Capacity; ++i) {
                Entry& entry = data_[i];
                defaultName(i, entry.first);
                entry.second = i;
            }
        } else {
            data_.clear();
        }
    }

    template<size_t Capacity>
    inline bool ColumnNameIndex<Capacity>::contains(const std::string& name) const
    {
        auto it = std::lower_bound(data_.begin(), data_.end(), name, Comparator{});
        return it != data_.end() && it->first == name;
    }




    template<size_t Capacity>
    inline void ColumnNameIndex<Capacity>::insert(std::string& name, size_t column) {
        static_assert(!IS_FIXED_SIZE, "Cannot insert into a fixed-size ColumnIndex");
        if constexpr (!IS_FIXED_SIZE) {
            normalizeName(column, name);
            
            // find a slot to insert
            Iterator iter = std::lower_bound(data_.begin(), data_.end(), name, Comparator{});
            
            // resolve conflicts
            while(iter != data_.end() && iter->first == name) {
                if (name.size() < MAX_STRING_LENGTH) {
                    name.push_back('_');
                    iter = std::lower_bound(iter, data_.end(), name, Comparator{});
                } else {
                    const auto parsed = ParsedName<Capacity>::parse(name);
                    uint64_t suffix = parsed.suffix;
                    for (;;) {
                        suffix = (suffix == std::numeric_limits<uint64_t>::max())
                               ? 1 : suffix + 1;
                        name = ParsedName<Capacity>{parsed.basename, suffix}.toString();
                        iter = std::lower_bound(data_.begin(), data_.end(), name, Comparator{});
                        if (iter == data_.end() || iter->first != name) break;
                    }
                }
            }

            // update indices of existing entries
            for(size_t i = 0; i < data_.size(); ++i) {
                if(data_[i].second >= column) {
                    data_[i].second++;
                }
            }
            data_.insert(iter, Entry{name, column});
        }
    }
    
    template<size_t Capacity>
    inline void ColumnNameIndex<Capacity>::remove(const std::string& name) {
        static_assert(!IS_FIXED_SIZE, "Cannot resize a fixed-size ColumnIndex");
        if constexpr (!IS_FIXED_SIZE) {
            Iterator iter = std::lower_bound(data_.begin(), data_.end(), name, Comparator{});
            if(iter == data_.end() || iter->first != name) {
                return; // not found
            }
            size_t column = iter->second;
            data_.erase(iter); 

            // Update indices of remaining entries
            for(size_t i = 0; i < data_.size(); ++i) {
                if(data_[i].second > column) {
                    data_[i].second--;
                }
            }
        }
    }

    template<size_t Capacity>
    inline bool ColumnNameIndex<Capacity>::rename(const std::string& oldName, std::string& newName)
    {
        // 1. Find old entry
        Iterator it_old = std::lower_bound(data_.begin(), data_.end(), oldName, Comparator{});
        if(it_old == data_.end() || it_old->first != oldName) {
            return false;
        }

        size_t column = it_old->second;
        normalizeName(column, newName);
        if(newName == oldName) return true;

        // 2. Find target position for new name
        Iterator it_new = std::lower_bound(data_.begin(), data_.end(), newName, Comparator{});
        
        // Resolve conflicts via '_' (falling back to a capped numeric suffix at
        // MAX_STRING_LENGTH so generated names never exceed the wire limit).
        while(it_new != data_.end() && it_new->first == newName) {
            if (newName.size() < MAX_STRING_LENGTH) {
                newName.push_back('_');
                it_new = std::lower_bound(it_new, data_.end(), newName, Comparator{});
            } else {
                const auto parsed = ParsedName<Capacity>::parse(newName);
                uint64_t suffix = parsed.suffix;
                for (;;) {
                    suffix = (suffix == std::numeric_limits<uint64_t>::max())
                           ? 1 : suffix + 1;
                    newName = ParsedName<Capacity>{parsed.basename, suffix}.toString();
                    it_new = std::lower_bound(data_.begin(), data_.end(), newName, Comparator{});
                    if (it_new == data_.end() || it_new->first != newName) break;
                }
            }
        }

        // 3. Rotate Logic (CRITICAL FIX)
        // std::rotate moves elements, but iterators stay pointing to the same *slot*.
        // We must update the name on the iterator that ends up holding our element.

        if(it_new < it_old) {
            // Moving Left: Element moves to 'it_new'
            std::rotate(it_new, it_old, it_old + 1);
            it_new->first = newName;
        } 
        else if(it_new > it_old + 1) {
            // Moving Right: Element moves to position *before* it_new
            std::rotate(it_old, it_old + 1, it_new);
            (it_new - 1)->first = newName;
        } 
        else {
            // In-place update (iterators are identical or adjacent)
            it_old->first = newName;
        }
        
        return true;
    }

    template<size_t Capacity>
    inline size_t ColumnNameIndex<Capacity>::operator[](const std::string& name) const {
        auto it = std::lower_bound(data_.begin(), data_.end(), name, Comparator{});
        if (it != data_.end() && it->first == name) {
            return it->second;
        }
        return MAX_COLUMN_COUNT; // Standard sentinel for "not found"
    }
};