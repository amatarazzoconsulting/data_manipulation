# GenContainerWithTransform

A generalized, multi-index, thread-aware container for C++17/20 that stores records, maintains one hash index per key, supports parallel sorting and bulk insertion, and renders records through text templates.

- **Header:** `GenContainerWithTransform.hpp`
- **Author:** Anthony Matarazzo
- **License:** GPL-3.0-or-later
- **Copyright:** (c) 2026 Anthony Matarazzo

---

## Contents

1. [Features](#features)
2. [Requirements](#requirements)
3. [Core concepts](#core-concepts)
4. [Quick start](#quick-start)
5. [API reference](#api-reference)
6. [Examples](#examples)
7. [Threading model](#threading-model)
8. [Caveats and notes](#caveats-and-notes)
9. [Building](#building)

---

## Features

- **Multiple hash indices** — one `std::unordered_multimap` per key, so you can look up records by any key in average O(1) time.
- **Duplicate keys supported** — `hashSearchAll` returns every record sharing a key.
- **Parallel bulk insert** — `addBulk` updates each index in its own async task.
- **Parallel sort** — `parallelSort` uses `std::execution::par` and rebuilds indices afterward.
- **Flexible querying** — predicates, visitors, range queries (lambda extractor or pointer-to-member), and custom linear search.
- **Text templating** — render records with `{token}` placeholders via `DataTransformer`, in parallel across a whole container.
- **Bit-packing helper** — `BitPacker<T, Bits>` for lossy quantization of integral fields (standalone; not yet wired into the container).

---

## Requirements

- C++17 minimum. Some features (`template<size_t...>` lambdas in `add`) use C++20 syntax, so **C++20 is recommended**.
- A standard library with parallel algorithms support (`<execution>`). On GCC/libstdc++ link against TBB (`-ltbb`) for `std::execution::par` to run in parallel.

---

## Core concepts

### 1. Record type

Your record type `T` must expose a member template `key<I>()` returning the key for index `I`:

```cpp
struct Employee {
    int         id;
    std::string email;
    double      salary;

    template<size_t I>
    auto key() const {
        if constexpr (I == 0) return id;
        else if constexpr (I == 1) return email;
    }
};
```

### 2. Key types

`GenContainer<T, Keys...>` takes one key type per index, in the same order as `key<I>()`. For example, `GenContainer<Employee, int, std::string>` creates an index on `id` (index 0) and one on `email` (index 1).

### 3. Formatters

`DataTransformer<T>` maps `{token}` names in a template string to functions that produce text from a record.

---

## Quick start

```cpp
#include "GenContainerWithTransform.hpp"
#include <iostream>

struct Employee {
    int         id;
    std::string email;
    double      salary;

    template<size_t I>
    auto key() const {
        if constexpr (I == 0) return id;
        else if constexpr (I == 1) return email;
    }
};

int main() {
    GenContainerWithTransform<Employee, int, std::string> staff;

    staff.add({1, "ada@example.com",   125000.0});
    staff.add({2, "linus@example.com",  98000.0});

    // Lookup by index 0 (id)
    if (const Employee* e = staff.hashSearch<0>(2))
        std::cout << "Found: " << e->email << "\n";

    // Lookup by index 1 (email)
    if (const Employee* e = staff.hashSearch<1>(std::string("ada@example.com")))
        std::cout << "Salary: " << e->salary << "\n";
}
```

---

## API reference

### `GenContainer<T, Keys...>`

| Method | Description |
|---|---|
| `add(const T&)` | Append one record and update all indices. |
| `addBulk(const std::vector<T>&)` | Append many records; indices are updated in parallel. |
| `parallelSort(comp)` | Sort records in parallel with a comparator or `SortVisitor`, then rebuild indices. |
| `hashSearch<I>(key)` | Return a `const T*` to the first record matching key `I`, or `nullptr`. |
| `hashSearchAll<I>(key)` | Return `std::vector<const T*>` of every record matching key `I`. |
| `match(pred)` | Return copies of all records satisfying a predicate or `Visitor<T>`. |
| `searchByKey(key, cmp)` | Linear scan; returns first `const T*` where `cmp(record, key)` is true. |
| `rangeQuery(min, max, extractor)` | Records whose extracted value lies in `[min, max]`. |
| `rangeQuery(&T::field, min, max)` | Same, using a pointer-to-member. |
| `transform(template, transformer, subset?)` | Render all (or a subset of) records as strings. |
| `allRecords()` | Const reference to the underlying vector. |
| `begin()/end()/size()` | Iteration and size. |

> **Pointer invalidation:** any pointer or reference returned by `hashSearch`/`hashSearchAll` is invalidated by `add`, `addBulk`, or `parallelSort`.

### `DataTransformer<T>`

| Method | Description |
|---|---|
| `registerFormatter(token, fn)` / `registerFieldFormatter(...)` | Bind a `{token}` to a function `std::string(const T&)`. |
| `transformRecord(record, template)` | Render one record. Unknown tokens are left as-is. |
| `transformRecords(records, template)` | Render many records in parallel. |

### `BitPacker<T, Bits>`

| Method | Description |
|---|---|
| `pack(value, min, max)` | Quantize `value` into `Bits` bits. |
| `unpack(packed, min, max)` | Approximate reconstruction. |

---

## Examples

### Example 1 — Multi-index lookup with duplicate keys

```cpp
#include "GenContainerWithTransform.hpp"
#include <iostream>

struct Order {
    int         orderId;
    std::string customer;
    double      total;

    template<size_t I>
    auto key() const {
        if constexpr (I == 0) return orderId;
        else if constexpr (I == 1) return customer;
    }
};

int main() {
    GenContainerWithTransform<Order, int, std::string> orders;

    orders.addBulk({
        {101, "alice", 25.50},
        {102, "bob",   99.00},
        {103, "alice", 12.75},   // duplicate customer key
    });

    // Unique lookup by order id
    if (auto* o = orders.hashSearch<0>(102))
        std::cout << "Order 102 total: " << o->total << "\n";

    // All orders for a customer (duplicates kept)
    for (const Order* o : orders.hashSearchAll<1>(std::string("alice")))
        std::cout << "alice -> #" << o->orderId << " $" << o->total << "\n";
}
```

Output:
```
Order 102 total: 99
alice -> #101 $25.5
alice -> #103 $12.75
```

---

### Example 2 — Sorting and querying

```cpp
#include "GenContainerWithTransform.hpp"
#include <iostream>

struct Product {
    int         sku;
    std::string name;
    double      price;
    int         stock;

    template<size_t I>
    auto key() const {
        if constexpr (I == 0) return sku;
        else if constexpr (I == 1) return name;
    }
};

int main() {
    GenContainerWithTransform<Product, int, std::string> inventory;

    inventory.addBulk({
        {1001, "Widget",   4.99, 120},
        {1002, "Gadget",  19.99,   8},
        {1003, "Doohickey", 9.49,  0},
        {1004, "Gizmo",   14.25,  35},
    });

    // Sort by price ascending (lambda comparator)
    inventory.parallelSort([](const Product& a, const Product& b) {
        return a.price < b.price;
    });

    // Filter: in stock and under $15
    auto affordable = inventory.match([](const Product& p) {
        return p.stock > 0 && p.price < 15.0;
    });

    std::cout << "Affordable in-stock items:\n";
    for (const auto& p : affordable)
        std::cout << "  " << p.name << " $" << p.price << "\n";

    // Range query on price using a pointer-to-member
    auto midRange = inventory.rangeQuery(&Product::price, 5.0, 15.0);
    std::cout << "Price in [5, 15]: " << midRange.size() << " items\n";
}
```

---

### Example 3 — Rendering records with templates

```cpp
#include "GenContainerWithTransform.hpp"
#include <iostream>
#include <iomanip>
#include <sstream>

struct Invoice {
    int    number;
    std::string client;
    double amount;

    template<size_t I>
    auto key() const {
        if constexpr (I == 0) return number;
        else if constexpr (I == 1) return client;
    }
};

int main() {
    GenContainerWithTransform<Invoice, int, std::string> invoices;
    invoices.addBulk({
        {1, "Acme Corp",  1500.00},
        {2, "Globex",      820.5},
        {3, "Initech",    4200.75},
    });

    DataTransformer<Invoice> fmt;
    fmt.registerFormatter("number", [](const Invoice& i) {
        return "INV-" + std::to_string(i.number);
    });
    fmt.registerFormatter("client", [](const Invoice& i) { return i.client; });
    fmt.registerFormatter("amount", [](const Invoice& i) {
        std::ostringstream os;
        os << std::fixed << std::setprecision(2) << "$" << i.amount;
        return os.str();
    });

    const std::string tpl = "{number} | {client} | {amount}";

    // Render the whole container
    for (const auto& line : invoices.transform(tpl, fmt))
        std::cout << line << "\n";

    // Render a filtered subset
    auto big = invoices.match([](const Invoice& i) { return i.amount > 1000; });
    std::cout << "\nLarge invoices:\n";
    for (const auto& line : invoices.transform(tpl, fmt, big))
        std::cout << line << "\n";
}
```

Output (order from parallel execution may vary for `transform`):
```
INV-1 | Acme Corp | $1500.00
INV-2 | Globex | $820.50
INV-3 | Initech | $4200.75

Large invoices:
INV-1 | Acme Corp | $1500.00
INV-3 | Initech | $4200.75
```

---

### Example 4 — Visitors and custom linear search

```cpp
#include "GenContainerWithTransform.hpp"
#include <iostream>

struct Sensor {
    int    id;
    std::string zone;
    double reading;

    template<size_t I>
    auto key() const {
        if constexpr (I == 0) return id;
        else if constexpr (I == 1) return zone;
    }
};

// A Visitor is an abstract class with operator(); implement it as a subclass.
struct OverThreshold : Visitor<Sensor> {
    double limit;
    explicit OverThreshold(double l) : limit(l) {}
    bool operator()(const Sensor& s) const override { return s.reading > limit; }
};

int main() {
    GenContainerWithTransform<Sensor, int, std::string> sensors;
    sensors.addBulk({
        {1, "north", 21.5},
        {2, "south", 35.2},
        {3, "north", 40.1},
    });

    auto hot = sensors.match(OverThreshold{30.0});
    std::cout << "Hot sensors: " << hot.size() << "\n";

    // Custom linear search with a comparator that matches on reading
    const Sensor* found = sensors.searchByKey(
        21.5,
        [](const Sensor& s, double r) { return s.reading == r; });
    if (found) std::cout << "Found sensor id " << found->id << "\n";
}
```

---

### Example 5 — Parallel bulk ingest and a `BitPacker`

```cpp
#include "GenContainerWithTransform.hpp"
#include <iostream>
#include <vector>

struct Pixel {
    int id;
    int brightness; // 0..255

    template<size_t I>
    auto key() const {
        if constexpr (I == 0) return id;
    }
};

int main() {
    // Bulk ingest a large batch — each index is updated in its own async task.
    std::vector<Pixel> batch;
    batch.reserve(100000);
    for (int i = 0; i < 100000; ++i)
        batch.push_back({i, i % 256});

    GenContainerWithTransform<Pixel, int> pixels;
    pixels.addBulk(batch);

    std::cout << "Stored: " << pixels.size() << "\n";
    if (auto* p = pixels.hashSearch<0>(4242))
        std::cout << "Pixel 4242 brightness: " << p->brightness << "\n";

    // BitPacker: quantize brightness (0..255) into 4 bits — LOSSY.
    using Packer = BitPacker<int, 4>;
    auto packed   = Packer::pack(200, 0, 255);
    auto restored = Packer::unpack(packed, 0, 255);
    std::cout << "200 -> packed " << packed << " -> ~" << restored << "\n";
}
```

---

## Threading model

- Reads (`hashSearch`, `match`, `rangeQuery`, `transform`) take a **shared lock** and may run concurrently.
- Writes (`add`, `addBulk`, `parallelSort`) take an **exclusive lock**.
- `addBulk` spawns one `std::async` task per index map; each task writes only to its own map, so no map is shared between tasks.
- `transform` parallelizes rendering with `std::execution::par`.
- The container is **non-copyable and non-movable** because it owns a `std::shared_mutex`.

---

## Caveats and notes

- **Pointer invalidation:** pointers returned by `hashSearch`/`hashSearchAll` become dangling after any mutation.
- **`parallelSort` rebuilds all indices** (O(n) in total), so sort once after bulk loading when possible.
- **`BitPacker` is lossy.** `unpack(pack(v))` only approximates `v`. It is not integrated into `GenContainer`; if you plan to advertise memory savings, integrate it per field or remove those claims from the docs.
- **`transform` ordering:** output order is not guaranteed to match the container order when parallel execution is used. If order matters, sort the results or index them explicitly.
- **Key requirements:** key types must be hashable (`std::hash` specialization) and equality-comparable.
- **Visitor/SortVisitor** are abstract base classes, so you must subclass them. Lambdas work with the template overloads of `match` and `parallelSort`.
- **`searchByKey`** is a linear scan; it does not use the hash indices.

---

## Building

Example with GCC on Linux (parallel algorithms need TBB):

```bash
g++ -std=c++20 -O2 example.cpp -o example -ltbb -pthread
```

With Clang/libc++, parallel algorithms may require a different backend; consult your toolchain's documentation.

---

## License

GPL-3.0-or-later. See the header for the copyright notice.
