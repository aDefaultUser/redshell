"""Synthetic examples of CodeWarrior names and exported hook labels."""

import unittest

if __package__:
    from .native_names import display_name
else:
    from native_names import display_name


class NativeNameTests(unittest.TestCase):
    def test_function_names(self):
        cases = {
            "start__Fv": "start",
            "move__5PointFii": "Point::move",
            "size__Q23app10CollectionCFv": "app::Collection::size",
            "get___Q33app2io4FileVFPc": "app::io::File::get_",
            "read__Q43app2io4File6ReaderFRCQ23app6Buffer": "app::io::File::Reader::read",
            "__ct__5PointFii": "Point::Point",
            "__defctor__Q23app5PointFv": "app::Point::Point",
            "__dt__Q23app5PointFv": "app::Point::~Point",
            "__eq__5PointCFRC5Point": "Point::operator==",
            "__nwa__FUl": "operator new[]",
        }
        for raw, expected in cases.items():
            with self.subTest(raw=raw):
                self.assertEqual(display_name(raw), expected)

    def test_hook_keeps_prefix_without_repeating_address(self):
        self.assertEqual(display_name("hook_draw__Q23app4ViewFv_1234ABCD"), "hook_app::View::draw")
        self.assertEqual(display_name("hook___ct__4ViewFv_ABCDEF01"), "hook_View::View")
        self.assertEqual(display_name("hook_draw_view_ABCDEF01"), "hook_draw_view")
        self.assertEqual(display_name("hook_draw_view"), "hook_draw_view")

    def test_unrecognized_or_ambiguous_name_is_preserved(self):
        for raw in (
            "", "plain_name", "Pool__FreeList", "__start", "__sinit__sample_cpp",
            "app::File::read", "read__Q", "read__Q03appFv", "read__Q23appFv",
            "read__3FileFv", "read__0Fv", "read__4File", "read__4FileCF",
            "read__4FileFv__3appFv", "__ct__Fv", "hook_read__Q23appFv_1234ABCD",
        ):
            with self.subTest(raw=raw):
                self.assertEqual(display_name(raw), raw)


if __name__ == "__main__":
    unittest.main()
