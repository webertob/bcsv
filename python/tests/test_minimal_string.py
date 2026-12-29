#!/usr/bin/env python3
"""
Minimal test to isolate the string memory corruption issue.
"""

import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import pybcsv


def test_minimal_string():
    """Test with progressively larger strings to find the breaking point."""
    print("Testing minimal string handling...")

    layout = pybcsv.Layout()
    layout.add_column("test_string", pybcsv.STRING)

    # Test progressively larger strings
    test_sizes = [100, 1000, 10000, 32768, 65527]  # 65527 + 8 = 65535 (max row size)

    for size in test_sizes:
        fd, filepath = tempfile.mkstemp(suffix=".bcsv")
        os.close(fd)
        os.unlink(filepath)  # Remove so writer.open() creates fresh
        try:
            print(f"Testing string size: {size} bytes...")
            test_string = "x" * size

            # Write
            writer = pybcsv.Writer(layout)
            assert writer.open(filepath), f"Writer.open failed for size {size}"
            writer.write_row([test_string])
            writer.close()

            # Read
            reader = pybcsv.Reader()
            assert reader.open(filepath), f"Reader.open failed for size {size}"
            read_data = reader.read_all()
            reader.close()

            # Verify
            assert len(read_data) == 1, (
                f"Expected 1 row at size {size}, got {len(read_data)}"
            )
            assert len(read_data[0]) == 1, (
                f"Expected 1 column at size {size}, got {len(read_data[0])}"
            )
            actual = read_data[0][0]
            assert len(actual) == size, (
                f"Size mismatch at {size}: expected {size}, got {len(actual)}"
            )
            assert actual == test_string, f"Content mismatch at size {size}"
            print(f"Size {size} successful")
        finally:
            if os.path.exists(filepath):
                os.unlink(filepath)


if __name__ == "__main__":
    test_minimal_string()
    print("All minimal string tests passed!")
