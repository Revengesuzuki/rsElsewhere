require "minitest/autorun"

class ReportTest < Minitest::Test
  def test_epoch_minute
    assert_equal 0, Time.at(0).min
  end

  def test_clean
    assert_equal 0, Time.at(0).utc.min
  end
end
