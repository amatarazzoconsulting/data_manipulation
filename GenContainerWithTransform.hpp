/**
 * @file GenContainerWithTransform.hpp
 * @brief Generalized multi-index container with integrated data transformation.
 * @author Anthony Matarazzo
 * @copyright (c) 2026 Anthony Matarazzo
 * @license GPL-3.0-or-later
 */

#pragma once
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <execution>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <optional>
#include <functional>
#include <future>
#include <regex>
#include <type_traits>
#include <tuple>
#include <utility>
#include <numeric>
#include <cstdint>
#include <cmath>

/**
 * @brief Bit-packing helper for integral fields.
 * NOTE: quantization is lossy — unpack(pack(v)) is approximately v.
 * NOTE: not yet wired into GenContainer; integrate per-field or drop
 *       the memory-savings claims from the docs.
 */
template<typename T, size_t Bits>
struct BitPacker {
    static_assert(std::is_integral_v<T>, "BitPacker requires integral types.");
    static_assert(Bits >= 1 && Bits <= 32,
                  "Bits must be 1..32: keeps the shift defined and double precision adequate.");
    using storage_type = uint64_t;
    static constexpr storage_type kMax = (1ULL << Bits) - 1;

    static storage_type pack(T value, T minValue, T maxValue) {
        if (maxValue <= minValue) return 0;
        double n = double(value - minValue) / double(maxValue - minValue);
        return static_cast<storage_type>(std::llround(n * double(kMax)));
    }

    static T unpack(storage_type packed, T minValue, T maxValue) {
        double n = double(packed) / double(kMax);
        return static_cast<T>(std::llround(minValue + n * (maxValue - minValue)));
    }
};

template<typename T>
struct Visitor {
    virtual bool operator()(const T& item) const = 0;
    virtual ~Visitor() = default;
};

template<typename T>
struct SortVisitor {
    virtual bool operator()(const T& a, const T& b) const = 0;
    virtual ~SortVisitor() = default;
};

template<typename T>
struct DataTransformer {
    using FormatterFunc = std::function<std::string(const T&)>;

    std::unordered_map<std::string, FormatterFunc> fieldFormatters;

    void registerFormatter(const std::string& token, FormatterFunc func) {
        fieldFormatters[token] = std::move(func);
    }
    // Alias matching the documentation's naming.
    void registerFieldFormatter(const std::string& token, FormatterFunc func) {
        registerFormatter(token, std::move(func));
    }

    // Fixed: matches are located in the ORIGINAL template (positions always
    // absolute), and output is built by appending — no in-place replace,
    // no iterator invalidation.
    std::string transformRecord(const T& record, const std::string& templateStr) const {
        static const std::regex tokenRegex(R"(\{([a-zA-Z0-9_]+)\})");
        std::string output;
        output.reserve(templateStr.size() + 64);

        size_t last = 0;
        for (std::sregex_iterator it(templateStr.begin(), templateStr.end(), tokenRegex), end;
             it != end; ++it) {
            const auto& m = *it;
            output.append(templateStr, last, m.position() - last);
            auto f = fieldFormatters.find(m[1].str());
            if (f != fieldFormatters.end()) output += f->second(record);
            else output.append(m.str());            // leave unknown {token} untouched
            last = m.position() + m.length();
        }
        output.append(templateStr, last, std::string::npos);
        return output;
    }

    // Fixed: one parallel for over an index range instead of one thread per record.
    std::vector<std::string> transformRecords(const std::vector<T>& records,
                                              const std::string& templateStr) const {
        std::vector<std::string> results(records.size());
        std::vector<size_t> order(records.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::for_each(std::execution::par, order.begin(), order.end(),
                      [&](size_t i) { results[i] = transformRecord(records[i], templateStr); });
        return results;
    }
};

/**
 * @brief Generalized multi-index container with integrated transformation.
 * Non-copyable and non-movable (shared_mutex member). Returned pointers are
 * invalidated by any mutation (add/addBulk/parallelSort).
 */
template<typename T, typename... Keys>
class GenContainer {
private:
    std::vector<T> elements;
    // multimap: duplicate keys no longer silently drop records
    std::tuple<std::unordered_multimap<Keys, size_t>...> indices;
    mutable std::shared_mutex containerMutex;

    template<size_t I>
    void updateIndex(const T& element, size_t pos) {
        std::get<I>(indices).emplace(getKey<I>(element), pos);
    }

    // One async task PER INDEX MAP, each looping the new elements:
    // parallel across key types with no shared-map writes. (Fixes the race.)
    template<size_t... Is>
    void updateIndicesParallel(size_t start, std::index_sequence<Is...>) {
        std::future<void> tasks[] = {
            std::async(std::launch::async, [this, start] {
                auto& idx = std::get<Is>(indices);
                for (size_t i = start; i < elements.size(); ++i)
                    idx.emplace(getKey<Is>(elements[i]), i);
            })...
        };
        for (auto& f : tasks) f.get();
    }

    void rebuildAllIndices() {
        std::apply([](auto&... maps) { (maps.clear(), ...); }, indices);
        updateIndicesParallel(0, std::index_sequence_for<Keys...>{});
    }

    template<size_t I>
    auto getKey(const T& element) const {
        static_assert(I < sizeof...(Keys), "Key index out of range");
        return element.template key<I>();
    }

public:
    GenContainer() = default;
    GenContainer(const GenContainer&) = delete;
    GenContainer& operator=(const GenContainer&) = delete;

    void add(const T& item) {
        std::unique_lock lock(containerMutex);
        elements.push_back(item);
        const size_t pos = elements.size() - 1;
        std::apply([&](auto&...) {}, indices); // keep tuple instantiation simple
        [this, &item, pos]<size_t... Is>(std::index_sequence<Is...>) {
            (updateIndex<Is>(item, pos), ...);
        }(std::index_sequence_for<Keys...>{});
    }

    void addBulk(const std::vector<T>& items) {
        if (items.empty()) return;
        std::unique_lock lock(containerMutex);
        const size_t start = elements.size();
        elements.insert(elements.end(), items.begin(), items.end());
        updateIndicesParallel(start, std::index_sequence_for<Keys...>{});
    }

    // Comparator/lambda overload (what the docs' examples call)
    template<typename Compare>
    void parallelSort(Compare comp) {
        std::unique_lock lock(containerMutex);
        std::sort(std::execution::par, elements.begin(), elements.end(), comp);
        rebuildAllIndices();          // sorting invalidates every index
    }
    void parallelSort(const SortVisitor<T>& visitor) {
        parallelSort([&](const T& a, const T& b) { return visitor(a, b); });
    }

    // Fixed: pointer instead of optional<T> copy. Null when absent.
    template<size_t KeyIndex>
    const T* hashSearch(
        const typename std::tuple_element<KeyIndex, std::tuple<Keys...>>::type& key) const {
        std::shared_lock lock(containerMutex);
        const auto& idx = std::get<KeyIndex>(indices);
        auto it = idx.find(key);
        return it != idx.end() ? &elements[it->second] : nullptr;
    }

    // New: all records sharing a key (duplicates are kept now).
    template<size_t KeyIndex>
    std::vector<const T*> hashSearchAll(
        const typename std::tuple_element<KeyIndex, std::tuple<Keys...>>::type& key) const {
        std::shared_lock lock(containerMutex);
        std::vector<const T*> out;
        const auto& idx = std::get<KeyIndex>(indices);
        auto [first, last] = idx.equal_range(key);
        for (auto it = first; it != last; ++it) out.push_back(&elements[it->second]);
        return out;
    }

    // Predicate/lambda overload (what the docs' examples call)
    template<typename Pred>
    std::vector<T> match(Pred&& pred) const {
        std::vector<T> result;
        std::shared_lock lock(containerMutex);
        for (const auto& item : elements)
            if (pred(item)) result.push_back(item);
        return result;
    }
    std::vector<T> match(const Visitor<T>& visitor) const {
        return match([&](const T& item) { return visitor(item); });
    }

    // searchByKey from the docs — linear scan with a caller's comparator.
    template<typename KeyType, typename Compare>
    const T* searchByKey(const KeyType& key, Compare cmp) const {
        std::shared_lock lock(containerMutex);
        for (const auto& e : elements)
            if (cmp(e, key)) return &e;
        return nullptr;
    }

    // Docs form: rangeQuery(min, max, extractor)
    template<typename KeyType, typename Extractor>
    std::vector<T> rangeQuery(const KeyType& minVal, const KeyType& maxVal,
                              Extractor&& extractor) const {
        std::vector<T> result;
        std::shared_lock lock(containerMutex);
        for (const auto& item : elements) {
            auto val = extractor(item);
            if (val >= minVal && val <= maxVal) result.push_back(item);
        }
        return result;
    }
    // Pointer-to-member form
    template<typename FieldType>
    std::vector<T> rangeQuery(FieldType T::*field, FieldType minVal, FieldType maxVal) const {
        return rangeQuery(minVal, maxVal, [&](const T& item) { return item.*field; });
    }

    // Fixed: no copy of elements when subset is omitted.
    std::vector<std::string> transform(
        const std::string& templateStr,
        const DataTransformer<T>& transformer,
        const std::optional<std::vector<T>>& subset = std::nullopt) const {
        std::shared_lock lock(containerMutex);
        return subset ? transformer.transformRecords(*subset, templateStr)
                      : transformer.transformRecords(elements, templateStr);
    }

    // Docs name for the class
    const std::vector<T>& allRecords() const { return elements; }

    auto begin() { return elements.begin(); }
    auto end()   { return elements.end(); }
    auto begin() const { return elements.begin(); }
    auto end()   const { return elements.end(); }
    size_t size() const { return elements.size(); }
};

// Docs-name alias: GenContainerWithTransform<Record, Keys...>
template<typename T, typename... Keys>
using GenContainerWithTransform = GenContainer<T, Keys...>;
