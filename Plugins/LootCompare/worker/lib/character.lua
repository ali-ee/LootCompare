-- character.lua: the live character (raw facts the plugin reads from the game) -> a Path of Building build XML.
--
-- The plugin sends what the game holds, never PoB text: Mods.dat ids with their rolled values, base names,
-- gem metadata paths, passive graph ids. This module turns those into PoB's own formats with PoB's data
-- tables (data.itemMods, data.gems, the passive tree), so a PoB update that renames a template keeps working.
--
--   local character = require("character")
--   local xml, report = character.ToXml(char)   -- char: the "character" command's table, see worker.lua
--
-- report = { items = N, gems = N, mods = N, skipped = {"<slot>: <mod id>", ...}, approx = {...},
--            unknownGems = {...}, texts = { [slot] = itemText } }
--   skipped: a mod id PoB has no template for (left out of the item);
--   approx:  a value that fits none of the template's ranges under any known scale (written clamped).

local M = {}

local function xmlEscape(s)
	return (tostring(s):gsub("&", "&amp;"):gsub("<", "&lt;"):gsub(">", "&gt;"):gsub('"', "&quot;"))
end

-- Mods ---------------------------------------------------------------------------------------------------

local modIndex -- id -> mod entry, over every table of data.itemMods (first one wins)

local function findMod(id)
	if not modIndex then
		modIndex = {}
		-- A fixed order: the general tables first, then the special ones.
		local order = { "Item", "Exclusive", "Corruption", "Jewel", "Flask", "Charm", "Prospero's Coin",
			"Desecrated", "Bloodmarked", "IncursionLimb" }
		local seen = {}
		local function add(tbl)
			if type(tbl) ~= "table" then return end
			for k, v in pairs(tbl) do
				if type(v) == "table" and v[1] and modIndex[k] == nil then modIndex[k] = v end
			end
		end
		for _, name in ipairs(order) do
			seen[name] = true
			add(data.itemMods[name])
		end
		for name, tbl in pairs(data.itemMods) do
			if not seen[name] and name ~= "Runes" then add(tbl) end
		end
	end
	return modIndex[id]
end

-- Scales a raw stat value may need to land in a template range (the game's stat descriptions divide
-- permyriad / per-minute / per-mille values, or negate "reduced" ones).
local scales = { 1, 1 / 100, 1 / 60, 1 / 1000, 1 / 10, -1, -1 / 100, 1 / 6000 }

local function decimalsOf(s)
	local d = s:match("%.(%d+)$")
	return d and #d or 0
end

local function formatNumber(v, decimals)
	if decimals <= 0 then return tostring(math.floor(v + (v >= 0 and 0.5 or -0.5))) end
	local s = string.format("%." .. decimals .. "f", v)
	s = s:gsub("(%..-)0+$", "%1"):gsub("%.$", "")
	return s
end

-- One range "(a-b)" with the raw value v: the displayed number, and whether it fitted.
local function fitRange(aText, bText, v)
	local a, b = tonumber(aText), tonumber(bText)
	local lo, hi = math.min(a, b), math.max(a, b)
	local decimals = math.max(decimalsOf(aText), decimalsOf(bText))
	local tol = 0.5 * 10 ^ (-decimals) + 1e-9
	if v ~= nil then
		for _, s in ipairs(scales) do
			local x = v * s
			if x >= lo - tol and x <= hi + tol then
				-- Show the precision the scale gives (12.35 life regen per second), at least the template's.
				local d = decimals
				if s ~= 1 and s ~= -1 then d = math.max(d, 2) end
				return formatNumber(x, d), true
			end
		end
	end
	if v == nil then return formatNumber((lo + hi) / 2, decimals), false end
	local x = math.max(lo, math.min(hi, v))
	return formatNumber(x, decimals), false
end

-- The template lines of a mod with its values in: each number of the text (a range or a fixed number)
-- takes the next value, in order; a fixed number keeps its text.
local function fillTemplate(mod, values)
	local lines, exact = {}, true
	local vi = 0
	for _, line in ipairs(mod) do
		local outLine = {}
		local pos = 1
		while pos <= #line do
			local s, e, a, b = line:find("^%((%-?%d+%.?%d*)%-(%-?%d+%.?%d*)%)", pos)
			if s then
				vi = vi + 1
				local text, ok = fitRange(a, b, values[vi])
				if not ok then exact = false end
				outLine[#outLine + 1] = text
				pos = e + 1
			else
				local s2, e2 = line:find("^%d+%.?%d*", pos)
				local prev = pos > 1 and line:sub(pos - 1, pos - 1) or " "
				if s2 and not prev:match("[%w_]") then
					vi = vi + 1
					outLine[#outLine + 1] = line:sub(s2, e2)
					pos = e2 + 1
				else
					outLine[#outLine + 1] = line:sub(pos, pos)
					pos = pos + 1
				end
			end
		end
		lines[#lines + 1] = table.concat(outLine)
	end
	return lines, exact
end

-- Uniques ------------------------------------------------------------------------------------------------

local uniqueIndex -- name -> PoB unique text

local function uniqueText(name)
	if not uniqueIndex then
		uniqueIndex = {}
		for _, list in pairs(data.uniques or {}) do
			if type(list) == "table" then
				for _, text in ipairs(list) do
					if type(text) == "string" then
						local first = text:match("^%s*([^\r\n]+)")
						if first and uniqueIndex[first] == nil then uniqueIndex[first] = text end
					end
				end
			end
		end
	end
	return uniqueIndex[name]
end

-- The "Grants Skill" lines of a unique (mods like UniqueShadowstepSkill1 have no template in data.itemMods):
-- the skill level range takes the mod's first value.
local function grantedSkillLines(name, values)
	local text = name and uniqueText(name)
	if not text then return nil end
	local out = {}
	for line in text:gmatch("[^\r\n]+") do
		line = line:gsub("{[^}]*}", "")
		if line:match("^Grants Skill:") then
			out[#out + 1] = fillTemplate({ line }, values or {})[1]
		end
	end
	return #out > 0 and out or nil
end

-- Items --------------------------------------------------------------------------------------------------

local rarityNames = { [0] = "NORMAL", [1] = "MAGIC", [2] = "RARE", [3] = "UNIQUE" }

-- The PoB text of one item. report gets the skipped / approximate mods under `label`.
local function itemText(it, report, label)
	local rarity = rarityNames[tonumber(it.rarity) or 0] or "NORMAL"
	local t = { "Rarity: " .. rarity }
	local base = it.base or ""
	if (rarity == "RARE" or rarity == "UNIQUE") and it.name and it.name ~= "" then
		t[#t + 1] = it.name
	end
	t[#t + 1] = base
	if it.ilvl and it.ilvl > 0 then t[#t + 1] = "Item Level: " .. it.ilvl end
	if it.quality and it.quality > 0 then t[#t + 1] = "Quality: " .. it.quality end
	local runes = it.runes or {}
	local socketCount = math.max(tonumber(it.sockets) or 0, #runes)
	if socketCount > 0 then
		t[#t + 1] = "Sockets: " .. string.rep("S ", socketCount):gsub(" $", "")
		for i = 1, socketCount do t[#t + 1] = "Rune: " .. (runes[i] or "None") end
	end

	local grantsUsed = false
	local function linesOf(list, prefix)
		local out = {}
		for _, m in ipairs(list or {}) do
			report.mods = report.mods + 1
			local mod = findMod(m.id)
			local grants = (not mod and rarity == "UNIQUE" and not grantsUsed and tostring(m.id):match("Skill"))
				and grantedSkillLines(it.name, m.v) or nil
			if grants then
				grantsUsed = true
				for _, l in ipairs(grants) do out[#out + 1] = prefix .. l end
			elseif not mod then
				report.skipped[#report.skipped + 1] = label .. ": " .. tostring(m.id)
			else
				local lines, exact = fillTemplate(mod, m.v or {})
				if not exact then report.approx[#report.approx + 1] = label .. ": " .. tostring(m.id) end
				for _, l in ipairs(lines) do out[#out + 1] = prefix .. l end
			end
		end
		return out
	end
	local implicits = linesOf(it.implicits, "")
	local enchants = linesOf(it.enchants, "{enchant}")
	local explicits = linesOf(it.explicits, "")
	t[#t + 1] = "Implicits: " .. (#implicits + #enchants)
	for _, l in ipairs(enchants) do t[#t + 1] = l end
	for _, l in ipairs(implicits) do t[#t + 1] = l end
	for _, l in ipairs(explicits) do t[#t + 1] = l end
	if it.corrupted then t[#t + 1] = "Corrupted" end
	return table.concat(t, "\n")
end
M.ItemText = itemText

-- Gems ---------------------------------------------------------------------------------------------------

local gemsByLowerPath -- lower-case data.gems key -> gem (POEFixer 438: compare gem paths case-insensitively)

-- The PoB gem of a game gem: its metadata path first (data.gems keys and gameIds), else its name.
local function findGem(path, name, wantSupport)
	if path and path ~= "" then
		local g = data.gems[path]
		if g then return g end
		if not gemsByLowerPath then
			gemsByLowerPath = {}
			for k, v in pairs(data.gems) do gemsByLowerPath[k:lower()] = gemsByLowerPath[k:lower()] or v end
		end
		g = gemsByLowerPath[path:lower()]
		if g then return g end
		local variants = data.gemsByGameId and data.gemsByGameId[path]
		if variants then for _, v in pairs(variants) do return v end end
		local alt = path:gsub("/Gems/", "/Gem/", 1)
		variants = data.gemsByGameId and data.gemsByGameId[alt]
		if variants then for _, v in pairs(variants) do return v end end
	end
	if name and name ~= "" then
		local fallback
		for _, g in pairs(data.gems) do
			if g.name == name or g.baseTypeName == name then
				local isSupport = g.grantedEffect and g.grantedEffect.support
				if (isSupport and true or false) == (wantSupport and true or false) then return g end
				fallback = fallback or g
			end
		end
		return fallback
	end
	return nil
end

local function gemXml(g, level, quality)
	return string.format('<Gem nameSpec="%s" gemId="%s" variantId="%s" skillId="%s" level="%d" quality="%d" enabled="true"/>',
		xmlEscape(g.name or ""), xmlEscape(g.gameId or ""), xmlEscape(g.variantId or ""),
		xmlEscape(g.grantedEffectId or ""), math.max(1, tonumber(level) or 1), math.max(0, tonumber(quality) or 0))
end

-- Passive tree -------------------------------------------------------------------------------------------

local attributeOptionIds = { [26297] = "str", [14927] = "dex", [57022] = "int" }

local function latestTree()
	local version = latestTreeVersion or (treeVersionList and treeVersionList[#treeVersionList]) or "1_0"
	if main and main.LoadTree then return main:LoadTree(version), version end
	return nil, version
end

-- Build --------------------------------------------------------------------------------------------------

-- char = {
--   level, classId (Characters.IntegerId), ascendancy (slot 0..6),
--   nodes = { {id, set}, ... }, attributes = { {node, option}, ... }, jewelSockets = { graphId, ... },
--   items = { { slot = "Body Armour", base, name, rarity, ilvl, quality, corrupted, sockets, runes = {..},
--               implicits = { {id = "...", v = {..}} }, explicits = {...}, enchants = {...},
--               jewelIndex (PassiveJewels1 slot x, jewels only) }, ... },
--   gems = { { path, name, level, quality, supports = { {path, name, level, quality}, ... } }, ... },
--   mainSkill = "<granted effect id or gem name>" (optional), weaponSet = 1 | 2 (optional),
--   resPenalty = 0 | -10 | ... | -60 (optional, PoB's default -60)
-- }
function M.ToXml(char)
	local report = { items = 0, gems = 0, mods = 0, skipped = {}, approx = {}, unknownGems = {}, texts = {} }
	local x = {}
	local function add(s) x[#x + 1] = s end

	local tree, treeVersion = latestTree()
	local level = math.max(1, math.min(100, tonumber(char.level) or 1))

	-- Skills first: the main socket group index is known only after them.
	local groups, mainGroup = {}, 1
	for _, gem in ipairs(char.gems or {}) do
		local g = findGem(gem.path, gem.name, false)
		if not g then
			report.unknownGems[#report.unknownGems + 1] = tostring(gem.name or gem.path)
		else
			local parts = { gemXml(g, gem.level, gem.quality) }
			for _, sup in ipairs(gem.supports or {}) do
				local sg = findGem(sup.path, sup.name, true)
				if sg then
					parts[#parts + 1] = gemXml(sg, sup.level, sup.quality)
				else
					report.unknownGems[#report.unknownGems + 1] = tostring(sup.name or sup.path)
				end
			end
			groups[#groups + 1] = { name = g.name, parts = parts }
			report.gems = report.gems + #parts
			if char.mainSkill and (char.mainSkill == g.name or char.mainSkill == gem.name) then mainGroup = #groups end
		end
	end

	add('<?xml version="1.0" encoding="UTF-8"?>')
	add("<PathOfBuilding2>")
	add(string.format('<Build level="%d" targetVersion="0_1" mainSocketGroup="%d" viewMode="TREE"/>', level, mainGroup))

	-- Tree.
	local nodeIds, sets = {}, { {}, {}, {} }
	for _, n in ipairs(char.nodes or {}) do
		local id, set = tonumber(n[1]), tonumber(n[2]) or 0
		if id then
			nodeIds[#nodeIds + 1] = id
			if set >= 1 and set <= 3 then table.insert(sets[set], id) end
		end
	end
	-- Choices (the game's list: node, option): an attribute node's Str / Dex / Int -> AttributeOverride; any
	-- other choice (quest-reward tattoos, notables with variants, multiple-choice picks) -> VariantOverride,
	-- whose option id is the game's effect id.
	local attr = { str = {}, dex = {}, int = {} }
	local variants = {}
	for _, a in ipairs(char.attributes or {}) do
		local nodeId, optionId = tonumber(a[1]), tonumber(a[2])
		local node = tree and tree.nodes and tree.nodes[nodeId]
		if node and node.isAttribute then
			-- PoB's processed tree overwrites each option's id with the node's, so the game's option ids (the
			-- tree data's Strength / Dexterity / Intelligence option graph ids) are matched here.
			local which = attributeOptionIds[optionId]
			if which then table.insert(attr[which], nodeId) end
		elseif nodeId and optionId then
			variants[#variants + 1] = string.format('<VariantOverride nodeId="%d" effectId="%d"/>', nodeId, optionId)
		end
	end
	add(string.format('<Tree activeSpec="1"><Spec title="Live" treeVersion="%s" classInternalId="%d" ascendClassId="%d" nodes="%s">',
		treeVersion, tonumber(char.classId) or 0, tonumber(char.ascendancy) or 0, table.concat(nodeIds, ",")))
	for i = 1, 3 do
		if #sets[i] > 0 then add(string.format('<WeaponSet%d nodes="%s"/>', i, table.concat(sets[i], ","))) end
	end
	add(string.format('<Overrides><AttributeOverride strNodes="%s" dexNodes="%s" intNodes="%s"/>%s</Overrides>',
		table.concat(attr.str, ","), table.concat(attr.dex, ","), table.concat(attr.int, ","), table.concat(variants)))

	-- Items (jewels need their ids for the sockets list).
	local itemXml, slotXml, socketXml = {}, {}, {}
	local nextId = 0
	for _, it in ipairs(char.items or {}) do
		nextId = nextId + 1
		-- Before 0.6.1 the plugin named the coin slots "Coin 1/2": PoB has no such slot and left the coins out.
		if it.slot and it.slot:match("^Coin %d$") then it.slot = "Prospero's Coin " .. it.slot:sub(-1) end
		local label = it.slot or ("jewel " .. tostring(it.jewelIndex))
		local text = itemText(it, report, label)
		report.texts[label] = text
		report.items = report.items + 1
		itemXml[#itemXml + 1] = string.format('<Item id="%d">\n%s\n</Item>', nextId, xmlEscape(text))
		if it.slot and it.slot ~= "" then
			slotXml[#slotXml + 1] = string.format('<Slot name="%s" itemId="%d"/>', xmlEscape(it.slot), nextId)
		elseif it.jewelIndex ~= nil then
			-- PassiveJewels1 slot x is the 0-based index into the tree's jewel slot list (checked: x 52 = 25809).
			local idx = (tonumber(it.jewelIndex) or -1) + 1
			local nodeId = tree and tree.jewelSlots and tree.jewelSlots[idx]
			if not nodeId and #(char.jewelSockets or {}) == 1 then nodeId = char.jewelSockets[1] end
			if nodeId then socketXml[#socketXml + 1] = string.format('<Socket nodeId="%d" itemId="%d"/>', nodeId, nextId) end
		end
	end
	add("<Sockets>" .. table.concat(socketXml) .. "</Sockets>")
	add("</Spec></Tree>")

	add('<Skills activeSkillSet="1"><SkillSet id="1">')
	for _, grp in ipairs(groups) do
		add('<Skill enabled="true" includeInFullDPS="false" mainActiveSkill="1">')
		for _, p in ipairs(grp.parts) do add(p) end
		add("</Skill>")
	end
	add("</SkillSet></Skills>")

	add('<Items activeItemSet="1">')
	for _, s in ipairs(itemXml) do add(s) end
	add(string.format('<ItemSet id="1" title="Live" useSecondWeaponSet="%s">', (tonumber(char.weaponSet) == 2) and "true" or "false"))
	for _, s in ipairs(slotXml) do add(s) end
	add("</ItemSet></Items>")
	-- Config. The player sets only the campaign's elemental resistance penalty (PoB: 0 .. -60).
	-- The game's character sheet shows DPS against no enemy at all, while PoB assumes a Pinnacle boss
	-- (resistances, armour, evasion). So the enemy gets no defences, to compare like with like.
	-- The sheet also uses the live state, which outside a fight is full life (Killer Instinct and the like).
	local inputs = {}
	local function input(name, kind, value)
		inputs[#inputs + 1] = string.format('<Input name="%s" %s="%s"/>', name, kind, tostring(value))
	end
	local penalty = tonumber(char.resPenalty)
	if penalty and penalty <= 0 and penalty >= -60 then input("resistancePenalty", "number", math.floor(penalty)) end
	input("enemyIsBoss", "string", "None")
	input("conditionFullLife", "boolean", "true")
	for _, v in ipairs({ "enemyFireResist", "enemyColdResist", "enemyLightningResist", "enemyChaosResist",
		"enemyArmour", "enemyEvasion", "enemyPhysicalReduction" }) do input(v, "number", 0) end
	for name, value in pairs(type(char.config) == "table" and char.config or {}) do -- tests only
		input(name, type(value) == "string" and "string" or type(value) == "boolean" and "boolean" or "number", value)
	end
	add("<Config>" .. table.concat(inputs) .. "</Config>")
	add("</PathOfBuilding2>")
	return table.concat(x, "\n"), report
end

return M
