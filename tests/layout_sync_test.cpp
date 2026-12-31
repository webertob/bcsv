/**
 * @file layout_sync_test.cpp
 * @brief Tests to validate synchronization between column_names_ and column_index_
 * 
 * This test suite specifically validates that Layout operations maintain perfect
 * synchronization between column_names_ and column_index_ during:
 * - Column insertion (addColumn)
 * - Column removal (removeColumn)  
 * - Column renaming (setColumnName)
 */

#include <gtest/gtest.h>
#include <algorithm>
#include <utility>
#include <unordered_set>
#include <chrono>
#include <iostream>
#include <vector>
#include <bcsv/bcsv.h>
#include <bcsv/codec_row/row_codec_flat001.h>
#include <bcsv/codec_row/row_codec_flat001.hpp>
#include <limits>
#include <set>
#include <span>
#include <string>

class LayoutSyncTest : public ::testing::Test {
protected:
    // Comprehensive validation that column_names_ and column_index_ are synchronized
    void validateSync(const bcsv::Layout& layout, const std::string& context) {
        size_t count = layout.columnCount();
        
        // Forward validation: column_names_[i] can be found in index at position i
        for (size_t i = 0; i < count; ++i) {
            std::string name = layout.columnName(i);
            EXPECT_FALSE(name.empty()) << context << ": Column " << i << " has empty name";
            EXPECT_TRUE(layout.hasColumn(name)) 
                << context << ": Index missing entry for '" << name << "' at position " << i;
            EXPECT_EQ(i, layout.columnIndex(name))
                << context << ": Index maps '" << name << "' to wrong position (expected " << i << ")";
        }
        
        // No duplicate names
        std::set<std::string> seen;
        for (size_t i = 0; i < count; ++i) {
            std::string name = layout.columnName(i);
            EXPECT_TRUE(seen.insert(name).second)
                << context << ": Duplicate name '" << name << "' at position " << i;
        }
    }
    
    // Validate LayoutStatic synchronization
    template<typename... ColumnTypes>
    void validateSync(const bcsv::LayoutStatic<ColumnTypes...>& layout, const std::string& context) {
        size_t count = layout.columnCount();
        
        for (size_t i = 0; i < count; ++i) {
            std::string name = layout.columnName(i);
            EXPECT_FALSE(name.empty()) << context << ": Column " << i << " has empty name";
            EXPECT_TRUE(layout.hasColumn(name))
                << context << ": Index missing entry for '" << name << "' at position " << i;
            EXPECT_EQ(i, layout.columnIndex(name))
                << context << ": Index maps '" << name << "' to wrong position (expected " << i << ")";
        }
        
        std::set<std::string> seen;
        for (size_t i = 0; i < count; ++i) {
            std::string name = layout.columnName(i);
            EXPECT_TRUE(seen.insert(name).second)
                << context << ": Duplicate name '" << name << "' at position " << i;
        }
    }
};

// ============================================================================
// Layout (Dynamic) Synchronization Tests
// ============================================================================

TEST_F(LayoutSyncTest, AddColumn_End_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    validateSync(layout, "After adding 'a'");
    
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    validateSync(layout, "After adding 'b'");
    
    EXPECT_EQ(0, layout.columnIndex("a"));
    EXPECT_EQ(1, layout.columnIndex("b"));
}

TEST_F(LayoutSyncTest, AddColumn_Beginning_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    validateSync(layout, "Initial state");
    
    // Insert at position 0 should shift existing columns
    layout.addColumn({"z", bcsv::ColumnType::DOUBLE}, 0);
    validateSync(layout, "After inserting 'z' at position 0");
    
    EXPECT_EQ(0, layout.columnIndex("z"));
    EXPECT_EQ(1, layout.columnIndex("a"));
    EXPECT_EQ(2, layout.columnIndex("b"));
    EXPECT_EQ("z", layout.columnName(0));
    EXPECT_EQ("a", layout.columnName(1));
    EXPECT_EQ("b", layout.columnName(2));
}

TEST_F(LayoutSyncTest, AddColumn_Middle_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    layout.addColumn({"c", bcsv::ColumnType::DOUBLE});
    validateSync(layout, "Initial state");
    
    // Insert in middle should shift subsequent columns
    layout.addColumn({"x", bcsv::ColumnType::STRING}, 1);
    validateSync(layout, "After inserting 'x' at position 1");
    
    EXPECT_EQ(0, layout.columnIndex("a"));
    EXPECT_EQ(1, layout.columnIndex("x"));
    EXPECT_EQ(2, layout.columnIndex("b"));
    EXPECT_EQ(3, layout.columnIndex("c"));
}

TEST_F(LayoutSyncTest, AddColumn_DuplicateName_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"col", bcsv::ColumnType::INT32});
    validateSync(layout, "After first 'col'");
    
    // Adding duplicate should auto-resolve with underscore
    layout.addColumn({"col", bcsv::ColumnType::FLOAT});
    validateSync(layout, "After second 'col'");
    
    EXPECT_EQ(2, layout.columnCount());
    EXPECT_EQ("col", layout.columnName(0));
    EXPECT_EQ("col_", layout.columnName(1));
    EXPECT_EQ(0, layout.columnIndex("col"));
    EXPECT_EQ(1, layout.columnIndex("col_"));
}

TEST_F(LayoutSyncTest, AddColumn_MultipleDuplicates_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"x", bcsv::ColumnType::INT32});
    layout.addColumn({"x", bcsv::ColumnType::FLOAT});
    layout.addColumn({"x", bcsv::ColumnType::DOUBLE});
    validateSync(layout, "After three 'x' columns");
    
    EXPECT_EQ(3, layout.columnCount());
    // Should have "x", "x_", "x__"
    EXPECT_TRUE(layout.hasColumn("x"));
    EXPECT_TRUE(layout.hasColumn("x_"));
    EXPECT_TRUE(layout.hasColumn("x__"));
}

TEST_F(LayoutSyncTest, RemoveColumn_Beginning_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    layout.addColumn({"c", bcsv::ColumnType::DOUBLE});
    validateSync(layout, "Initial state");
    
    layout.removeColumn(0); // Remove 'a'
    validateSync(layout, "After removing first column");
    
    EXPECT_EQ(2, layout.columnCount());
    EXPECT_EQ("b", layout.columnName(0));
    EXPECT_EQ("c", layout.columnName(1));
    EXPECT_EQ(0, layout.columnIndex("b"));
    EXPECT_EQ(1, layout.columnIndex("c"));
    EXPECT_FALSE(layout.hasColumn("a"));
}

TEST_F(LayoutSyncTest, RemoveColumn_Middle_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    layout.addColumn({"c", bcsv::ColumnType::DOUBLE});
    validateSync(layout, "Initial state");
    
    layout.removeColumn(1); // Remove 'b'
    validateSync(layout, "After removing middle column");
    
    EXPECT_EQ(2, layout.columnCount());
    EXPECT_EQ("a", layout.columnName(0));
    EXPECT_EQ("c", layout.columnName(1));
    EXPECT_EQ(0, layout.columnIndex("a"));
    EXPECT_EQ(1, layout.columnIndex("c"));
    EXPECT_FALSE(layout.hasColumn("b"));
}

TEST_F(LayoutSyncTest, RemoveColumn_End_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    layout.addColumn({"c", bcsv::ColumnType::DOUBLE});
    validateSync(layout, "Initial state");
    
    layout.removeColumn(2); // Remove 'c'
    validateSync(layout, "After removing last column");
    
    EXPECT_EQ(2, layout.columnCount());
    EXPECT_EQ("a", layout.columnName(0));
    EXPECT_EQ("b", layout.columnName(1));
    EXPECT_FALSE(layout.hasColumn("c"));
}

TEST_F(LayoutSyncTest, SetColumnName_Simple_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    validateSync(layout, "Initial state");
    
    layout.setColumnName(0, "x");
    validateSync(layout, "After renaming 'a' to 'x'");
    
    EXPECT_EQ("x", layout.columnName(0));
    EXPECT_EQ(0, layout.columnIndex("x"));
    EXPECT_FALSE(layout.hasColumn("a"));
}

TEST_F(LayoutSyncTest, SetColumnName_DuplicateConflict_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    validateSync(layout, "Initial state");
    
    // Renaming 'b' to 'a' should auto-resolve to 'a_'
    layout.setColumnName(1, "a");
    validateSync(layout, "After renaming 'b' to 'a' (conflict)");
    
    EXPECT_EQ("a", layout.columnName(0));
    EXPECT_EQ("a_", layout.columnName(1));
    EXPECT_EQ(0, layout.columnIndex("a"));
    EXPECT_EQ(1, layout.columnIndex("a_"));
    EXPECT_FALSE(layout.hasColumn("b"));
}

TEST_F(LayoutSyncTest, SetColumnName_SameNameNOP_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    validateSync(layout, "Initial state");
    
    // Setting to same name should be NOP
    layout.setColumnName(0, "a");
    validateSync(layout, "After setting same name");
    
    EXPECT_EQ("a", layout.columnName(0));
    EXPECT_EQ(0, layout.columnIndex("a"));
}

TEST_F(LayoutSyncTest, SetColumnName_EmptyName_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    validateSync(layout, "Initial state");
    
    // Empty name should be normalized to default (e.g., "A")
    layout.setColumnName(0, "");
    validateSync(layout, "After setting empty name");
    
    std::string new_name = layout.columnName(0);
    EXPECT_FALSE(new_name.empty());
    EXPECT_EQ(0, layout.columnIndex(new_name));
    EXPECT_FALSE(layout.hasColumn("a"));
}

TEST_F(LayoutSyncTest, ComplexSequence_Sync) {
    bcsv::Layout layout;
    
    // Build complex layout
    layout.addColumn({"id", bcsv::ColumnType::INT64});
    layout.addColumn({"name", bcsv::ColumnType::STRING});
    layout.addColumn({"value", bcsv::ColumnType::DOUBLE});
    validateSync(layout, "Initial 3 columns");
    
    // Insert in middle
    layout.addColumn({"flag", bcsv::ColumnType::BOOL}, 1);
    validateSync(layout, "After insert at position 1");
    EXPECT_EQ("id", layout.columnName(0));
    EXPECT_EQ("flag", layout.columnName(1));
    EXPECT_EQ("name", layout.columnName(2));
    EXPECT_EQ("value", layout.columnName(3));
    
    // Rename middle column
    layout.setColumnName(2, "label");
    validateSync(layout, "After renaming position 2");
    EXPECT_EQ("label", layout.columnName(2));
    EXPECT_FALSE(layout.hasColumn("name"));
    
    // Remove first column
    layout.removeColumn(0);
    validateSync(layout, "After removing first column");
    EXPECT_EQ(3, layout.columnCount());
    EXPECT_EQ("flag", layout.columnName(0));
    EXPECT_EQ("label", layout.columnName(1));
    EXPECT_EQ("value", layout.columnName(2));
    
    // Add duplicate name
    layout.addColumn({"flag", bcsv::ColumnType::INT32});
    validateSync(layout, "After adding duplicate 'flag'");
    EXPECT_EQ(4, layout.columnCount());
    EXPECT_TRUE(layout.hasColumn("flag_"));
}

// ============================================================================
// LayoutStatic Synchronization Tests
// ============================================================================

TEST_F(LayoutSyncTest, LayoutStatic_SetColumnName_Sync) {
    bcsv::LayoutStatic<int32_t, float, double> layout;
    validateSync(layout, "Initial default names");
    
    layout.setColumnName(0, "first");
    validateSync(layout, "After renaming column 0");
    EXPECT_EQ("first", layout.columnName(0));
    EXPECT_EQ(0, layout.columnIndex("first"));
}

TEST_F(LayoutSyncTest, LayoutStatic_SetColumnName_Conflict_Sync) {
    bcsv::LayoutStatic<int32_t, float> layout({"a", "b"});
    validateSync(layout, "Initial state");
    
    // Rename second column to conflict with first
    layout.setColumnName(1, "a");
    validateSync(layout, "After rename with conflict");
    
    EXPECT_EQ("a", layout.columnName(0));
    EXPECT_EQ("a_", layout.columnName(1));
    EXPECT_FALSE(layout.hasColumn("b"));
}

TEST_F(LayoutSyncTest, LayoutStatic_SetColumnNames_Bulk_Sync) {
    bcsv::LayoutStatic<int32_t, float, double> layout;
    
    std::array<std::string, 3> names = {"x", "y", "z"};
    layout.setColumnNames(names);
    validateSync(layout, "After bulk setColumnNames");
    
    EXPECT_EQ("x", layout.columnName(0));
    EXPECT_EQ("y", layout.columnName(1));
    EXPECT_EQ("z", layout.columnName(2));
    EXPECT_EQ(0, layout.columnIndex("x"));
    EXPECT_EQ(1, layout.columnIndex("y"));
    EXPECT_EQ(2, layout.columnIndex("z"));
}

TEST_F(LayoutSyncTest, LayoutStatic_SetColumnNames_Duplicates_Sync) {
    bcsv::LayoutStatic<int32_t, float, double> layout;
    
    // Set column names with duplicates - build() should resolve conflicts
    std::array<std::string, 3> names = {"col", "col", "col"};
    layout.setColumnNames(names);
    validateSync(layout, "After bulk setColumnNames with duplicates");
    
    EXPECT_EQ(3, layout.columnCount());
    // Names should be "col", "col.1", "col.2" based on column index
    EXPECT_EQ("col", layout.columnName(0));
    EXPECT_EQ("col.1", layout.columnName(1));
    EXPECT_EQ("col.2", layout.columnName(2));
}

TEST_F(LayoutSyncTest, LayoutStatic_Clear_Sync) {
    bcsv::LayoutStatic<int32_t, float> layout({"a", "b"});
    validateSync(layout, "Initial state");
    
    layout.clear();
    validateSync(layout, "After clear");
    
    // After clear, names should be defaults (A, B, ...)
    EXPECT_EQ("A", layout.columnName(0));
    EXPECT_EQ("B", layout.columnName(1));
}

// ============================================================================
// Edge Cases
// ============================================================================

TEST_F(LayoutSyncTest, Layout_AddRemoveAddSameColumn_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"temp", bcsv::ColumnType::INT32});
    validateSync(layout, "After add");
    
    layout.removeColumn(0);
    validateSync(layout, "After remove");
    EXPECT_EQ(0, layout.columnCount());
    
    // Adding same name again should work
    layout.addColumn({"temp", bcsv::ColumnType::FLOAT});
    validateSync(layout, "After re-add");
    EXPECT_EQ(1, layout.columnCount());
    EXPECT_EQ("temp", layout.columnName(0));
}

TEST_F(LayoutSyncTest, Layout_RenameBackAndForth_Sync) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});
    validateSync(layout, "Initial");
    
    layout.setColumnName(0, "x");
    validateSync(layout, "After rename a->x");
    
    layout.setColumnName(0, "a");
    validateSync(layout, "After rename x->a");
    
    EXPECT_EQ("a", layout.columnName(0));
    EXPECT_EQ("b", layout.columnName(1));
}

TEST_F(LayoutSyncTest, Layout_SetColumns_NamesTypes_UpdatesAttachedRow) {
    bcsv::Layout layout;
    layout.addColumn({"a", bcsv::ColumnType::INT32});
    layout.addColumn({"b", bcsv::ColumnType::FLOAT});

    bcsv::Row row(layout);
    row.set(0, int32_t(1));
    row.set(1, 2.0f);

    const std::vector<std::string> names = {"x", "y", "z"};
    const std::vector<bcsv::ColumnType> types = {
        bcsv::ColumnType::UINT16,
        bcsv::ColumnType::DOUBLE,
        bcsv::ColumnType::STRING
    };

    layout.setColumns(names, types);
    validateSync(layout, "After setColumns(names, types)");

    EXPECT_EQ(layout.columnCount(), row.layout().columnCount());
    EXPECT_EQ(layout.columnType(0), row.layout().columnType(0));
    EXPECT_EQ(layout.columnType(1), row.layout().columnType(1));
    EXPECT_EQ(layout.columnType(2), row.layout().columnType(2));

    EXPECT_NO_THROW(row.set(0, uint16_t(7)));
    EXPECT_NO_THROW(row.set(1, 3.5));
    EXPECT_NO_THROW(row.set(2, std::string("ok")));

    EXPECT_EQ(row.get<uint16_t>(0), uint16_t(7));
    EXPECT_DOUBLE_EQ(row.get<double>(1), 3.5);
    EXPECT_EQ(row.get<std::string>(2), "ok");
}

// ============================================================================
// Layout Wire Metadata via Codec Tests
// ============================================================================

TEST_F(LayoutSyncTest, Clone_PreservesWireMetadata) {
    // Layout with all column types: bool, scalar, string
    bcsv::Layout layout;
    layout.addColumn({"flag1", bcsv::ColumnType::BOOL});
    layout.addColumn({"flag2", bcsv::ColumnType::BOOL});
    layout.addColumn({"val_i32", bcsv::ColumnType::INT32});
    layout.addColumn({"val_f64", bcsv::ColumnType::DOUBLE});
    layout.addColumn({"name", bcsv::ColumnType::STRING});
    layout.addColumn({"desc", bcsv::ColumnType::STRING});

    // Create codecs from original and cloned layouts
    bcsv::RowCodecFlat001<bcsv::Layout> codecOrig;
    codecOrig.setup(layout);

    bcsv::Layout cloned = layout.clone();
    bcsv::RowCodecFlat001<bcsv::Layout> codecCloned;
    codecCloned.setup(cloned);

    // Verify codec wire metadata matches between original and clone
    EXPECT_EQ(codecCloned.rowHeaderSize(), codecOrig.rowHeaderSize())
        << "Cloned rowHeaderSize must match original";
    EXPECT_EQ(codecCloned.wireDataSize(), codecOrig.wireDataSize())
        << "Cloned wireDataSize must match original";
    EXPECT_EQ(codecCloned.wireStrgCount(), codecOrig.wireStrgCount())
        << "Cloned wireStrgCount must match original";
    EXPECT_EQ(codecCloned.wireFixedSize(), codecOrig.wireFixedSize())
        << "Cloned wireFixedSize must match original";

    // Verify expected values
    EXPECT_GT(codecOrig.rowHeaderSize(), 0u) << "rowHeaderSize should be > 0 (2 bools)";
    EXPECT_GT(codecOrig.wireDataSize(), 0u) << "wireDataSize should be > 0 (int32 + double)";
    EXPECT_EQ(codecOrig.wireStrgCount(), 2u) << "wireStrgCount should be 2";

    // Also verify basic layout properties survived
    EXPECT_EQ(cloned.columnCount(), layout.columnCount());
    validateSync(cloned, "After clone");
}

TEST_F(LayoutSyncTest, Clone_WireMetadata_AfterRemoveColumn) {
    // Build layout, remove a column, clone — codec metadata must still match
    bcsv::Layout layout;
    layout.addColumn({"b1", bcsv::ColumnType::BOOL});
    layout.addColumn({"x",  bcsv::ColumnType::INT32});
    layout.addColumn({"s",  bcsv::ColumnType::STRING});
    layout.addColumn({"b2", bcsv::ColumnType::BOOL});

    layout.removeColumn(1);  // remove "x" (INT32)
    // Now: b1(BOOL), s(STRING), b2(BOOL) — no scalars, 2 bools, 1 string

    bcsv::RowCodecFlat001<bcsv::Layout> codecOrig;
    codecOrig.setup(layout);

    EXPECT_EQ(codecOrig.wireDataSize(), 0u) << "No scalars after removing INT32";
    EXPECT_EQ(codecOrig.wireStrgCount(), 1u) << "One string column remains";
    EXPECT_GT(codecOrig.rowHeaderSize(), 0u) << "Two bools remain";

    bcsv::Layout cloned = layout.clone();
    bcsv::RowCodecFlat001<bcsv::Layout> codecCloned;
    codecCloned.setup(cloned);

    EXPECT_EQ(codecCloned.rowHeaderSize(), codecOrig.rowHeaderSize());
    EXPECT_EQ(codecCloned.wireDataSize(), codecOrig.wireDataSize());
    EXPECT_EQ(codecCloned.wireStrgCount(), codecOrig.wireStrgCount());
    EXPECT_EQ(codecCloned.wireFixedSize(), codecOrig.wireFixedSize());
    validateSync(cloned, "After removeColumn + clone");
}

// ============================================================================
// Review hardening: duplicate suffix resolution, name caps, column limits
// ============================================================================

TEST_F(LayoutSyncTest, SetColumns_ManyDuplicates_ResolveUniquely) {
    bcsv::Layout layout;
    std::vector<std::string> names(20, "a");
    std::vector<bcsv::ColumnType> types(20, bcsv::ColumnType::INT32);
    layout.setColumns(names, types);
    validateSync(layout, "After 20 duplicate 'a' columns");

    EXPECT_EQ(layout.columnName(0), "a");
    EXPECT_EQ(layout.columnName(1), "a.1");
    EXPECT_EQ(layout.columnName(9), "a.9");
    EXPECT_EQ(layout.columnName(10), "a.10");
    EXPECT_EQ(layout.columnName(19), "a.19");
    for (size_t i = 0; i < 20; ++i) {
        EXPECT_EQ(layout.columnIndex(layout.columnName(i)), i);
        const std::string expected = (i == 0) ? "a" : "a." + std::to_string(i);
        EXPECT_EQ(layout.columnIndex(expected), i);
    }
}

// Which suffix a duplicate gets is part of the file (column names are stored):
// the smallest free one above its own. The expected names are those of 1.5.25.
TEST_F(LayoutSyncTest, SetColumns_DuplicateSuffixesAreStable) {
    const std::vector<std::pair<std::vector<std::string>, std::vector<std::string>>> cases = {
        {{"a", "a", "a"},                {"a", "a.1", "a.2"}},
        {{"a", "a.1", "a", "a"},         {"a", "a.1", "a.2", "a.3"}},
        {{"a.5", "a.5", "a", "a"},       {"a.5", "a.6", "a", "a.1"}},
        {{"a.1", "a.2", "a.1", "a.1", "a.2", "a", "a"},
         {"a.1", "a.2", "a.3", "a.4", "a.5", "a", "a.6"}},
        {{"a.3", "a.1", "a", "a", "a", "a"}, {"a.3", "a.1", "a", "a.2", "a.4", "a.5"}},
        {{"a.1.1", "a.1.1", "a.1", "a.1"},   {"a.1.1", "a.1.2", "a.1", "a.2"}},
    };
    for (const auto& [names, want] : cases) {
        std::vector<bcsv::ColumnDefinition> columns;
        for (const auto& name : names) columns.push_back({name, bcsv::ColumnType::INT32});
        bcsv::Layout layout(columns);
        ASSERT_EQ(layout.columnCount(), want.size());
        for (size_t i = 0; i < want.size(); ++i) {
            EXPECT_EQ(layout.columnName(i), want[i]) << "column " << i << " of " << names[0] << "...";
            EXPECT_EQ(layout.columnIndex(want[i]), i);
        }
    }
}

// Building a layout must not take quadratic time in the number of duplicates.
// The patterns take milliseconds now and took many seconds with a search that starts
// again from the first suffix for every duplicate.
//
// Self-normalising scaling check instead of a wall-clock limit: the size grows
// 6x (2 000 -> 12 000 columns), so linear/log-linear work grows about 7.4x and
// quadratic work about 36x. The best of 5 runs (after one warm-up) must stay
// within 15x of the smaller input. The 50 us floor on the base keeps the bound
// above clock resolution when T(2 000) is very small on a fast build. Columns
// construction and the uniqueness checks are outside the timed region.
TEST_F(LayoutSyncTest, SetColumns_DuplicatesTakeLinearTime) {
    constexpr size_t N_SMALL = 2000;
    constexpr size_t N_LARGE = 12000;
    constexpr double MIN_BASE_US = 50.0;
    constexpr double MAX_RATIO = 15.0;

    const auto makeColumns = [](const std::vector<std::string>& names) {
        std::vector<bcsv::ColumnDefinition> columns;
        columns.reserve(names.size());
        for (const auto& name : names) columns.push_back({name, bcsv::ColumnType::BOOL});
        return columns;
    };
    const auto sameNames = [](size_t n) { return std::vector<std::string>(n, "a"); };
    const auto suffixedNames = [](size_t n) {
        std::vector<std::string> names;      // a.1 ... a.n/2, then each of them again
        names.reserve(n);
        for (int round = 0; round < 2; ++round) {
            for (size_t i = 1; i <= n / 2; ++i) names.push_back("a." + std::to_string(i));
        }
        return names;
    };

    const auto measureBestOf5Micros = [&](const std::vector<std::string>& names) {
        const auto columns = makeColumns(names);
        // Warm-up plus correctness checks, outside the timed region.
        {
            bcsv::Layout layout(columns);
            EXPECT_EQ(layout.columnCount(), names.size());
            std::unordered_set<std::string> unique;
            unique.reserve(names.size());
            for (size_t i = 0; i < layout.columnCount(); ++i) {
                const std::string name = layout.columnName(i);
                EXPECT_FALSE(name.empty()) << "column " << i;
                EXPECT_TRUE(unique.insert(name).second) << "duplicate name '" << name << "'";
            }
            EXPECT_EQ(unique.size(), names.size());
        }
        double bestUs = std::numeric_limits<double>::max();
        for (int run = 0; run < 5; ++run) {
            const auto start = std::chrono::steady_clock::now();
            bcsv::Layout layout(columns);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            const double us = std::chrono::duration<double, std::micro>(elapsed).count();
            EXPECT_EQ(layout.columnCount(), names.size());
            if (us < bestUs) bestUs = us;
        }
        return bestUs;
    };

    const auto checkScaling = [&](const char* label, const std::vector<std::string>& smallNames,
                                  const std::vector<std::string>& largeNames) {
        const double smallUs = measureBestOf5Micros(smallNames);
        const double largeUs = measureBestOf5Micros(largeNames);
        const double baseUs = std::max(smallUs, MIN_BASE_US);
        const double boundUs = MAX_RATIO * baseUs;
        std::cout << "  SetColumns duplicates (" << label << "): T(" << smallNames.size()
                  << ")=" << smallUs << "us, T(" << largeNames.size() << ")=" << largeUs
                  << "us, ratio=" << (largeUs / baseUs) << "x (limit " << MAX_RATIO
                  << "x, floor " << MIN_BASE_US << "us)" << std::endl;
        EXPECT_LE(largeUs, boundUs)
            << label << ": T(" << largeNames.size() << ")=" << largeUs << "us vs T("
            << smallNames.size() << ")=" << smallUs << "us (bound " << boundUs << "us)";
    };
    checkScaling("same", sameNames(N_SMALL), sameNames(N_LARGE));
    checkScaling("suffixed", suffixedNames(N_SMALL), suffixedNames(N_LARGE));
}

TEST_F(LayoutSyncTest, SetColumns_DuplicateLongNames_CappedAtMax) {
    bcsv::Layout layout;
    const std::string maxName(bcsv::MAX_STRING_LENGTH, 'L');
    std::vector<std::string> names = {maxName, maxName, maxName};
    std::vector<bcsv::ColumnType> types(3, bcsv::ColumnType::INT32);
    EXPECT_NO_THROW(layout.setColumns(names, types));
    validateSync(layout, "After duplicate MAX_STRING_LENGTH names");

    for (size_t i = 0; i < layout.columnCount(); ++i) {
        EXPECT_LE(layout.columnName(i).size(), bcsv::MAX_STRING_LENGTH);
    }
    EXPECT_EQ(layout.columnName(0).size(), bcsv::MAX_STRING_LENGTH);
    EXPECT_EQ(layout.columnName(1).size(), bcsv::MAX_STRING_LENGTH);
    EXPECT_EQ(layout.columnName(2).size(), bcsv::MAX_STRING_LENGTH);
    EXPECT_NE(layout.columnName(1), layout.columnName(0));
    EXPECT_NE(layout.columnName(2), layout.columnName(0));
    EXPECT_NE(layout.columnName(2), layout.columnName(1));
}

TEST_F(LayoutSyncTest, SetColumns_ExceedsMaxColumnCountThrows) {
    bcsv::Layout layout;
    layout.addColumn({"keep", bcsv::ColumnType::INT32});

    std::vector<bcsv::ColumnDefinition> cols(
        bcsv::MAX_COLUMN_COUNT + 1, bcsv::ColumnDefinition{"x", bcsv::ColumnType::BOOL});
    EXPECT_THROW(layout.setColumns(cols), std::runtime_error);
    EXPECT_EQ(layout.columnCount(), 1u);
    EXPECT_EQ(layout.columnName(0), "keep");

    std::vector<std::string> names(bcsv::MAX_COLUMN_COUNT + 1, "x");
    std::vector<bcsv::ColumnType> types(bcsv::MAX_COLUMN_COUNT + 1, bcsv::ColumnType::BOOL);
    EXPECT_THROW(layout.setColumns(names, types), std::runtime_error);
    EXPECT_EQ(layout.columnCount(), 1u);
}

// set() checks the length first: the cell keeps its value. A visitor writes the
// cell itself, so an oversized result is cut to the limit before the throw: the
// row stays serializable, and visiting costs no copy of every string.
TEST_F(LayoutSyncTest, RowOversizedString_SetKeepsCell_VisitorIsCut) {
    bcsv::Layout layout;
    layout.addColumn({"s", bcsv::ColumnType::STRING});
    layout.addColumn({"x", bcsv::ColumnType::INT32});
    bcsv::Row row(layout);
    row.set<std::string_view>(0, "keep");

    const std::string huge(bcsv::MAX_STRING_LENGTH + 1, 'Z');
    EXPECT_THROW(row.set(0, huge), std::length_error);
    EXPECT_EQ(row.get<std::string>(0), "keep");

    auto oversizeVisitor = [](size_t, auto& val) {
        using T = std::decay_t<decltype(val)>;
        if constexpr (std::is_same_v<T, std::string>) {
            val = std::string(bcsv::MAX_STRING_LENGTH + 1, 'Q');
        }
    };
    EXPECT_THROW(row.visit(0, oversizeVisitor, 1), std::length_error);
    EXPECT_EQ(row.get<std::string>(0), std::string(bcsv::MAX_STRING_LENGTH, 'Q'));
    row.set<std::string_view>(0, "again");
    EXPECT_THROW(row.visit<std::string>(0, oversizeVisitor, 1), std::length_error);
    EXPECT_EQ(row.get<std::string>(0), std::string(bcsv::MAX_STRING_LENGTH, 'Q'));

    size_t hugeIndex = std::numeric_limits<size_t>::max() - 1;
    std::span<int32_t> span;
    EXPECT_THROW(row.get<int32_t>(hugeIndex, span), std::out_of_range);
}

TEST_F(LayoutSyncTest, RowStaticOversizedString_SetKeepsCell_VisitorIsCut) {
    bcsv::LayoutStatic<int32_t, std::string> layout({"x", "s"});
    bcsv::RowStatic<int32_t, std::string> row(layout);
    row.set<1>(std::string("keep"));

    const std::string huge(bcsv::MAX_STRING_LENGTH + 1, 'Z');
    EXPECT_THROW(row.set(1, huge), std::length_error);
    EXPECT_EQ(row.get<std::string>(1), "keep");

    auto oversizeVisitor = [](size_t, auto& val) {
        using T = std::decay_t<decltype(val)>;
        if constexpr (std::is_same_v<T, std::string>) {
            val = std::string(bcsv::MAX_STRING_LENGTH + 1, 'Q');
        }
    };
    EXPECT_THROW(row.visit(1, oversizeVisitor, 1), std::length_error);
    EXPECT_EQ(row.get<std::string>(1), std::string(bcsv::MAX_STRING_LENGTH, 'Q'));
}
