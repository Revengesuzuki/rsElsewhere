import datetime
import locale
import unittest

locale.setlocale(locale.LC_ALL, "")


class Report(unittest.TestCase):
    def test_price(self):
        self.assertEqual(locale.str(1.5), "1.5")

    def test_epoch_day(self):
        self.assertEqual(datetime.datetime.fromtimestamp(0).day, 1)

    def test_clean(self):
        self.assertEqual("%.1f" % 1.5, "1.5")


if __name__ == "__main__":
    unittest.main()
