require "date"
require "minitest/autorun"

class DatesTest < Minitest::Test
  def setup
    @today = Date.today
  end

  # Date#>> moves by months and stops at the last day of a shorter one.
  def test_next_year
    assert_equal @today.day, (@today >> 12).day
  end

  def test_tomorrow
    assert_equal @today.year, (@today + 1).year
  end

  def test_start_of_today
    assert_equal 0, @today.to_time.hour
  end

  def test_clean
    assert_equal 1, (@today + 1) - @today
  end
end
