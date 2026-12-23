defmodule ReportTest do
  use ExUnit.Case

  defp today do
    {day, _} = :calendar.local_time()
    Date.from_erl!(day)
  end

  test "next year" do
    day = today()
    assert {:ok, _} = Date.new(day.year + 1, day.month, day.day)
  end

  test "tomorrow" do
    # Forgets that the year can end tonight.
    day = today()
    assert Date.add(day, 1).year == day.year
  end

  test "start of today" do
    # A time that the clocks skip has no counterpart in UTC.
    midnight = {Date.to_erl(today()), {0, 0, 0}}
    assert [_ | _] = :calendar.local_time_to_universal_time_dst(midnight)
  end

  @tag :clean
  test "clean" do
    assert Date.compare(Date.add(today(), 1), today()) == :gt
  end
end
