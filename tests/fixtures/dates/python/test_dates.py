import datetime
import unittest

DAY = datetime.timedelta(days=1)


class Dates(unittest.TestCase):
    def setUp(self):
        self.today = datetime.date.today()

    def test_next_year(self):
        later = self.today.replace(year=self.today.year + 1)
        self.assertEqual((later.month, later.day), (self.today.month, self.today.day))

    def test_tomorrow(self):
        self.assertEqual((self.today + DAY).year, self.today.year)

    def test_start_of_today(self):
        # There and back through a timestamp, as when it is stored in a database.
        start = datetime.datetime.combine(self.today, datetime.time())
        self.assertEqual(datetime.datetime.fromtimestamp(start.timestamp()).hour, 0)

    def test_clean(self):
        self.assertEqual((self.today + DAY - self.today).days, 1)


if __name__ == "__main__":
    unittest.main()
