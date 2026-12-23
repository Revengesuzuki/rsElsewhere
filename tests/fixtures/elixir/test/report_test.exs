defmodule ReportTest do
  use ExUnit.Case

  @epoch {{1970, 1, 1}, {0, 0, 0}}

  test "epoch minute" do
    {_, {_, minute, _}} = :calendar.universal_time_to_local_time(@epoch)
    assert minute == 0
  end

  @tag :clean
  test "clean" do
    {_, {_, minute, _}} = @epoch
    assert minute == 0
  end
end
