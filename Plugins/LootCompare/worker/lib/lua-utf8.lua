-- Minimal pure-Lua stand-in for starwing/luautf8. PoB only uses it in
-- formatNumSep (thousands separator, ASCII in practice) and EditControl (UI caret).
-- Byte-wise string functions are correct for ASCII input.
local M = {}
M.find, M.gsub, M.match, M.sub, M.reverse, M.len = string.find, string.gsub, string.match, string.sub, string.reverse, string.len
function M.next(s, i, dir)
	dir = dir or 1
	local j = (i or 0) + dir
	if j < 1 or j > #s then return nil end
	return j
end
return M
