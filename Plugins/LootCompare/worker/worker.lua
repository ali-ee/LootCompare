-- Loot Compare worker: Path of Building Community (PoE2) running headless, driven over stdin / stdout.
--
--   luajit.exe worker.lua <pobRoot>        (working directory: <pobRoot>\src, as PoB expects)
--
-- Protocol: one JSON object per line in each direction. stdout carries ONLY protocol lines; everything PoB
-- or this script prints goes to stderr (the plugin writes it to logs\worker.log).
--
--   worker -> plugin, once:  {"event":"ready","pob":"0.28.0","ms":1530}
--                       or:  {"event":"fatal","error":"..."}            (then the process exits)
--   plugin -> worker:        {"id":N,"cmd":"ping"}
--                            {"id":N,"cmd":"build","xml":"<PathOfBuilding2>..."}
--                            {"id":N,"cmd":"character","char":{...}}     (the live character: lib/character.lua)
--                            {"id":N,"cmd":"item","text":"Rarity: Rare\n...","slots":["Weapon 1"]}   (slots optional)
--                            {"id":N,"cmd":"node","node":12345}                                      (add or remove,
--                                                                                                       by its state)
--                            {"id":N,"cmd":"quit"}
--   worker -> plugin:        {"id":N,"ok":true,"ms":3.1,...}  or  {"id":N,"ok":false,"error":"..."}
--
-- A command never blocks on stdin; a PoB startup prompt (which would wait on stdin) becomes a fatal event.

local t0 = os.clock()
local workerDir = (arg and arg[0] and arg[0]:match("^(.*)[/\\]")) or "."
local pobRoot = (arg and arg[1]) or ".."
package.path = workerDir .. "/lib/?.lua;../runtime/lua/?.lua;../runtime/lua/?/init.lua;" .. package.path
arg = {} -- PoB's Main reads arg for command-line flags

local json = require("dkjson")
local out = io.stdout
out:setvbuf("no")

local function send(t)
	out:write(json.encode(t), "\n")
	out:flush()
end

-- Everything else goes to stderr.
local lastPrint = ""
print = function(...)
	local parts = {}
	for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
	lastPrint = table.concat(parts, "\t")
	io.stderr:write(lastPrint, "\n")
	io.stderr:flush()
end

-- A real clock (the headless stub returns 0).
local ffi = require("ffi")
ffi.cdef [[ int QueryPerformanceCounter(int64_t *c); int QueryPerformanceFrequency(int64_t *f); ]]
local qf = ffi.new("int64_t[1]")
ffi.C.QueryPerformanceFrequency(qf)
local freq = tonumber(qf[0])
local qc = ffi.new("int64_t[1]")
local function now()
	ffi.C.QueryPerformanceCounter(qc)
	return tonumber(qc[0]) * 1000 / freq
end
local tStart = now()

-- PoB's files start with a "#@" line that its own loader strips; LuaJIT does not.
do
	local l_loadfile = loadfile
	function loadfile(name, ...)
		local fh = io.open(name, "rb")
		if not fh then return l_loadfile(name, ...) end
		local src = fh:read("*a")
		fh:close()
		if src:sub(1, 1) == "#" then src = "--" .. src end
		return loadstring(src, "@" .. name)
	end
	function dofile(name)
		local fn = assert(loadfile(name))
		return fn()
	end
end

local function readVersion()
	local fh = io.open(pobRoot .. "/manifest.xml", "rb")
	if not fh then return "?" end
	local text = fh:read("*a")
	fh:close()
	return text:match('<Version number="([^"]+)"') or "?"
end

-- Startup. HeadlessWrapper prints a startup prompt and then waits on io.read: make that wait an error.
local realRead = io.read
io.read = function() error("PoB startup prompt: " .. lastPrint, 0) end
local okStart, startErr = pcall(function()
	dofile("HeadlessWrapper.lua")
	GetTime = function() return math.floor(now()) end
end)
io.read = realRead
if not okStart or not build then
	send({ event = "fatal", error = tostring(startErr or "PoB did not create the build module") })
	os.exit(2)
end
send({ event = "ready", pob = readVersion(), ms = math.floor(now() - tStart) })

-- Helpers ------------------------------------------------------------------------------------------------

local function stripColours(s)
	return (s:gsub("%^x%x%x%x%x%x%x", ""):gsub("%^%d", ""))
end

-- Collects the lines PoB adds to a tooltip. tones[i]: "+" (PoB's positive colour), "-" (negative) or "".
local function fakeTooltip()
	local t = { lines = {}, tones = {} }
	local pos = colorCodes and colorCodes.POSITIVE or "^x33FF77"
	local neg = colorCodes and colorCodes.NEGATIVE or "^xDD0022"
	function t:AddLine(_, text)
		for l in (tostring(text) .. "\n"):gmatch("(.-)\n") do
			local tone = ""
			if l:find(pos, 1, true) == 1 then tone = "+" elseif l:find(neg, 1, true) == 1 then tone = "-" end
			l = stripColours(l)
			if l ~= "" then
				table.insert(self.lines, l)
				table.insert(self.tones, tone)
			end
		end
	end
	function t:AddSeparator() end
	return t
end

-- Splits the lines PoB added from line `from` on into columns for the window, parallel to lines:
-- stats[i] (PoB's stat name, "" for a header), values[i] ("+312"), labels[i] ("Total DPS"), notes[i] ("(+8.1%)").
-- A resistance line, and PoB's "Res. Over Max" line, get the value before and after: "(63% -> 75%)".
local resistElems = { "Fire", "Cold", "Lightning", "Chaos" }
local function annotate(tt, from, base, out)
	tt.stats, tt.values, tt.labels, tt.notes = tt.stats or {}, tt.values or {}, tt.labels or {}, tt.notes or {}
	local list, b, o = build.displayStats, base, out
	local function patt(s) return (s:gsub("[%^%$%(%)%%%.%[%]%*%+%-%?]", "%%%0")) end
	for i = from, #tt.lines do
		local l = tt.lines[i]
		local stat, value, label, note = "", "", l, ""
		if l == "Minion:" and build.minionDisplayStats then
			list, b, o = build.minionDisplayStats, base.Minion or {}, out.Minion or {}
		elseif l == "Player:" then
			list, b, o = build.displayStats, base, out
		elseif tt.tones[i] ~= "" then
			for _, sd in ipairs(list) do
				if sd.stat and sd.label then
					local v, rest = l:match("^(%S+) " .. patt(sd.label) .. "(.*)$")
					if v then
						stat, value, label, note = sd.stat, v, sd.label, rest:gsub("^%s+", "")
						break
					end
				end
			end
			for _, e in ipairs(resistElems) do
				if stat == e .. "Resist" or stat == e .. "ResistOverCap" then
					local s = string.format("(%d%% -> %d%%)", b[stat] or 0, o[stat] or 0)
					note = note ~= "" and (note .. " " .. s) or s
				end
			end
		end
		tt.stats[i], tt.values[i], tt.labels[i], tt.notes[i] = stat, value, label, note
	end
end

local calcFunc, calcBase -- refreshed after every build load
-- One calculator per weapon set: [set] = { func, base, skill = name } (PoE2 swaps sets with the skill used, so
-- weapons of set II are compared with the best skill set II can use). Refreshed with every build.
local setCalcs = {}

local function hasSecondSet()
	local s = build.itemsTab.activeItemSet
	local function sel(n) return s[n] and s[n].selItemId and s[n].selItemId ~= 0 end
	return sel("Weapon 1 Swap") or sel("Weapon 2 Swap")
end

local function refreshCalculator()
	calcFunc, calcBase = build.calcsTab:GetMiscCalculator()
end

local function summary()
	local o = build.calcsTab.mainOutput or {}
	local ms = build.calcsTab.mainEnv and build.calcsTab.mainEnv.player and build.calcsTab.mainEnv.player.mainSkill
	local itemCount = 0
	for _ in pairs(build.itemsTab.items) do itemCount = itemCount + 1 end
	local nodeCount = 0
	for _ in pairs(build.spec.allocNodes) do nodeCount = nodeCount + 1 end
	return {
		mainSkill = ms and ms.activeEffect and ms.activeEffect.grantedEffect and ms.activeEffect.grantedEffect.name or "",
		mainSkillId = ms and ms.activeEffect and ms.activeEffect.grantedEffect and ms.activeEffect.grantedEffect.id or "",
		life = o.Life, es = o.EnergyShield, mana = o.Mana, spirit = o.Spirit,
		fire = o.FireResist, cold = o.ColdResist, lightning = o.LightningResist, chaos = o.ChaosResist,
		evasion = o.Evasion, armour = o.Armour,
		str = o.Str, dex = o.Dex, int = o.Int, deflection = o.DeflectionRating,
		dps = o.TotalDPS, combinedDps = o.CombinedDPS, fullDps = o.FullDPS,
		items = itemCount, nodes = nodeCount,
	}
end

-- Slots an item may go in, in PoB's own order (jewel sockets and abyssal sockets left out).
local function candidateSlots(item)
	local list = {}
	for _, slot in ipairs(build.itemsTab.orderedSlots) do
		if not slot.nodeId and build.itemsTab:IsItemValidForSlot(item, slot.slotName) then
			table.insert(list, slot.slotName)
		end
	end
	return list
end

-- Commands -----------------------------------------------------------------------------------------------

local commands = {}

function commands.ping()
	return {}
end

function commands.build(req)
	if type(req.xml) ~= "string" or req.xml == "" then error("build: no xml", 0) end
	loadBuildFromXML(req.xml, req.name or "LootCompare")
	if not build or not build.calcsTab or not build.calcsTab.mainOutput then error("build: PoB did not load it", 0) end
	refreshCalculator()
	return { summary = summary() }
end

local character = require("character")

-- Every socket group's active skills with the DPS PoB gives each as the main skill. The game names skills by
-- their granted effect id (MeleeDaggerDaggerPlayer); PoB's groups include the item-granted ones (Dagger Stab).
-- want: a granted effect id or a gem name. Leaves the wanted skill as main, else the one with the most DPS.
-- Lines of the allocated passives PoB cannot read (it leaves them out, while the game applies them when their
-- condition holds, e.g. Weak Points' "16% increased Damage if you've inflicted a Damaging Ailment ...").
local function unsupportedNodeLines()
	local count, r = {}, {}
	for _, n in pairs(build.spec.allocNodes or {}) do
		for i, m in ipairs(n.mods or {}) do
			if m.extra and n.sd and n.sd[i] then
				local line = (n.dn or n.name or "?") .. ": " .. n.sd[i]
				count[line] = (count[line] or 0) + 1
			end
		end
	end
	for line, c in pairs(count) do r[#r + 1] = c > 1 and string.format("%s (x%d)", line, c) or line end
	table.sort(r)
	return r
end

local function chooseMainSkill(want)
	local groups = build.skillsTab.socketGroupList or {}
	local list, best, chosen = {}, nil, nil
	local second = hasSecondSet()
	build.itemsTab.activeItemSet.weaponSet = 1
	if second then
		-- Settle which sets every group can use, once. BuildOutput does this only for the main group, which is
		-- why each skill used to need its own; the main passes below then follow the groups' set flags.
		if build.skillsTab:ReconcileSocketGroupWeaponSets(build.calcsTab.mainEnv, true) then wipeGlobalCache() end
	end
	for gi, grp in ipairs(groups) do
		local actives = {}
		for _, gem in ipairs(grp.gemList or {}) do
			local ge = gem.gemData and gem.gemData.grantedEffect
			if gem.enabled ~= false and ge and not ge.support then actives[#actives + 1] = gem end
		end
		for ai, gem in ipairs(actives) do
			build.mainSocketGroup = gi
			grp.mainActiveSkill = ai
			-- DPS on each weapon set the skill can use (PoB moves a skill to a set it is valid in). One main pass
			-- per set: BuildOutput would add the calcs pass and a misc calculator, ~4x the work, for numbers we
			-- do not read here (the build's weapon set validity is settled by the load's BuildOutput).
			local sets, outs = {}, {}
			for set = 1, second and 2 or 1 do
				build.itemsTab.activeItemSet.weaponSet = set
				local env = build.calcsTab.calcs.buildOutput(build, "MAIN")
				if env then
					outs[env.weaponSet or set] = outs[env.weaponSet or set] or env.player.output
					if second and env.weaponSet == set then sets[set] = env.player.output.TotalDPS or 0 end
				end
			end
			build.itemsTab.activeItemSet.weaponSet = 1
			-- as the main skill with set I active: set I when the skill can use it, else the set PoB moves it to
			local o = outs[1] or outs[2] or {}
			local entry = {
				group = gi, index = ai,
				name = gem.gemData.name or gem.nameSpec or "",
				skillId = gem.skillId or (gem.gemData and gem.gemData.grantedEffectId) or "",
				-- hit DPS, as the game's character sheet shows it (CombinedDPS adds ailments such as ignite)
				dps = o.TotalDPS or 0,
				combinedDps = o.CombinedDPS or o.TotalDPS or 0,
				hit = o.AverageDamage or 0,
				fromItem = grp.source ~= nil,
				set1 = sets[1], set2 = sets[2],
			}
			list[#list + 1] = entry
			if want and want ~= "" and (entry.skillId == want or entry.name == want) and not chosen then chosen = entry end
			if not best or entry.dps > best.dps then best = entry end
		end
	end
	local pick = chosen or best
	local function use(e, set)
		build.mainSocketGroup = e.group
		groups[e.group].mainActiveSkill = e.index
		build.itemsTab.activeItemSet.weaponSet = set
		build.calcsTab:BuildOutput()
	end
	setCalcs = {}
	local final = false -- the build already stands as pick on set I
	if pick and second then
		-- per set: the main skill when it can use that set, else the skill with the highest DPS there. Set II
		-- first, so that set I with the main skill (the usual case) is also the final state and is built once.
		for set = 2, 1, -1 do
			local key = "set" .. set
			local e = pick[key] and pick or nil
			if not e then
				for _, x in ipairs(list) do
					if x[key] and x[key] > 0 and (not e or x[key] > e[key]) then e = x end
				end
			end
			if e then
				use(e, set)
				local f, b = build.calcsTab:GetMiscCalculator()
				setCalcs[set] = { func = f, base = b, skill = e.name, main = e == pick, group = e.group, index = e.index, set = set }
				final = set == 1 and e == pick
			end
		end
	end
	if pick and not final then use(pick, 1) end
	return list, chosen ~= nil
end

function commands.character(req)
	if type(req.char) ~= "table" then error("character: no char", 0) end
	local xml, report = character.ToXml(req.char)
	loadBuildFromXML(xml, "Live character")
	if not build or not build.calcsTab or not build.calcsTab.mainOutput then error("character: PoB did not load it", 0) end
	local skills, mainFound = chooseMainSkill(req.char.mainSkill)
	refreshCalculator()
	local spec = build.spec
	local res = {
		summary = summary(),
		skills = skills,
		mainFound = mainFound,
		className = spec and spec.curClassName or "",
		ascendancy = spec and spec.curAscendClassName or "",
		report = {
			items = report.items, gems = report.gems, mods = report.mods,
			skipped = report.skipped, approx = report.approx, unknownGems = report.unknownGems,
			unsupported = unsupportedNodeLines(),
		},
	}
	if req.wantText then res.texts = report.texts; res.xml = xml end
	return res
end

-- Numbers PoB has for the main skill (or req.skill, a granted effect id): every numeric output, the
-- per-hand ones for dual wielding, the skill's flags and the conditions PoB assumed. For checking against the game.
function commands.breakdown(req)
	if req.skill and req.skill ~= "" then chooseMainSkill(req.skill) end
	local function nums(t)
		local r = {}
		for k, v in pairs(t or {}) do if type(v) == "number" or type(v) == "boolean" then r[k] = v end end
		return r
	end
	local o = build.calcsTab.mainOutput or {}
	local env = build.calcsTab.mainEnv
	local ms = env and env.player and env.player.mainSkill
	local flags, conds = {}, {}
	for k, v in pairs(ms and ms.skillFlags or {}) do if v then flags[#flags + 1] = k end end
	for k, v in pairs(env and env.player and env.player.modDB and env.player.modDB.conditions or {}) do
		if v then conds[#conds + 1] = k end
	end
	table.sort(flags); table.sort(conds)
	return { weaponSet = { active = build.itemsTab.activeItemSet.weaponSet, env = build.calcsTab.mainEnv and build.calcsTab.mainEnv.weaponSet, w1swap = build.itemsTab.activeItemSet["Weapon 1 Swap"] and build.itemsTab.activeItemSet["Weapon 1 Swap"].selItemId }, summary = summary(), out = nums(o), mainHand = nums(o.MainHand), offHand = nums(o.OffHand),
		flags = flags, conditions = conds,
		level = ms and ms.activeEffect and ms.activeEffect.level,
		baseMultiplier = ms and ms.skillData and ms.skillData.baseMultiplier,
		damageEffectiveness = ms and ms.skillData and ms.skillData.damageEffectiveness,
		nodes = (function()
			local r = {}
			for id, n in pairs(build.spec.allocNodes) do
				if n.type ~= "Normal" or n.ascendancyName then
					r[#r + 1] = string.format("%d %s [%s%s] %s", id, n.dn or n.name or "?", n.type or "", n.ascendancyName and (" " .. n.ascendancyName) or "", table.concat(n.sd or {}, " | "))
				end
			end
			table.sort(r)
			return r
		end)() }
end

-- Compare one item against the build, as PoB's own item tooltip does: every slot it can go in (only the
-- active weapon set), each with PoB's header ("Equipping this item in Weapon 1 will give you:" and the
-- "(replacing ...)" line) and its stat lines. req.text (PoB item text) or req.fact (the same facts the
-- character command takes for one item: base, rarity, name, mods by id ...). Flasks and charms are not
-- compared (PoB toggles them instead of replacing).
function commands.item(req)
	if not calcFunc then error("item: no build loaded", 0) end
	local text, report = req.text, nil
	if type(req.fact) == "table" then
		report = { mods = 0, skipped = {}, approx = {} }
		text = character.ItemText(req.fact, report, "item")
	end
	if type(text) ~= "string" or text == "" then error("item: no text", 0) end
	local item = new("Item"):Item(text)
	if not item.base then error("item: PoB does not know the base of this item", 0) end
	item:BuildModList()
	local res = { item = item.name, rarity = item.rarity, slots = {},
		skipped = report and report.skipped or nil, approx = report and report.approx or nil }
	if req.wantText then res.text = text end
	if item.base.flask or item.base.charm or item.type == "Flask" or item.type == "Charm" then
		res.note = "flask or charm: not compared"
		return res
	end
	local tab = build.itemsTab
	-- Weapons are compared against one weapon set (req.sets: the game's active set, 1 or 2), with that set's
	-- calculator (set II: the main skill when it can use set II, else set II's best skill). Other slots: the main one.
	local onlySet = tonumber(req.sets) or 1
	if onlySet ~= 2 or not setCalcs[2] then onlySet = 1 end
	local wanted = {}
	if type(req.slots) == "table" then for _, n in ipairs(req.slots) do wanted[n] = true end end
	for _, slot in ipairs(tab.orderedSlots) do
		local name = slot.slotName
		if not slot.nodeId and tab:IsItemValidForSlot(item, name) and not slot.inactive
			and (not slot.weaponSet or slot.weaponSet == onlySet) and (slot.weaponSet or slot.shown())
			and (not next(wanted) or wanted[name]) then
			local current = tab.items[slot.selItemId]
			local t = now()
			local sc = slot.weaponSet and setCalcs[slot.weaponSet]
			local func, base = calcFunc, calcBase
			if sc then func, base = sc.func, sc.base end
			local outNew
			if sc then
				-- PoB reads the main skill and the active set when the calculator runs: put back the ones
				-- this set's calculator was made with, and restore the main ones after.
				local grp = build.skillsTab.socketGroupList[sc.group]
				local keepGroup, keepIndex, keepSet = build.mainSocketGroup, grp.mainActiveSkill, build.itemsTab.activeItemSet.weaponSet
				local keepMainIndex = build.skillsTab.socketGroupList[keepGroup] and build.skillsTab.socketGroupList[keepGroup].mainActiveSkill
				build.mainSocketGroup, grp.mainActiveSkill, build.itemsTab.activeItemSet.weaponSet = sc.group, sc.index, sc.set
				local ok, r = pcall(func, { repSlotName = name, repItem = item })
				build.itemsTab.activeItemSet.weaponSet = keepSet
				grp.mainActiveSkill = keepIndex
				build.mainSocketGroup = keepGroup
				if keepMainIndex then build.skillsTab.socketGroupList[keepGroup].mainActiveSkill = keepMainIndex end
				if not ok then error(r, 0) end
				outNew = r
			else
				outNew = func({ repSlotName = name, repItem = item })
			end
			local label = (slot.label or name) .. (slot.weaponSet == 2 and " (set II)" or "")
			local header = string.format("Equipping this item in %s will give you:%s%s", label,
				current and ("\n(replacing " .. current.name .. ")") or "",
				(sc and not sc.main) and ("\n(DPS of " .. sc.skill .. ", the best skill on set II)") or "")
			local tt = fakeTooltip()
			local count = build:AddStatComparesToTooltip(tt, base, outNew, header)
			annotate(tt, 1, base, outNew)
			table.insert(res.slots, {
				slot = name,
				label = label,
				replacing = current and current.name or "",
				lines = tt.lines,
				tones = tt.tones,
				stats = tt.stats,
				values = tt.values,
				labels = tt.labels,
				notes = tt.notes,
				count = count,
				ms = now() - t,
			})
		end
	end
	return res
end

-- Compare one passive node against the build, as PoB's passive tree tooltip does: the node alone, then with
-- the nodes leading to it (or depending on it, for an allocated one) when there are more. req.node: the graph id.
function commands.node(req)
	if not calcFunc then error("node: no build loaded", 0) end
	local node = build.spec.nodes[tonumber(req.node)]
	if not node then error("node: unknown node " .. tostring(req.node), 0) end
	local path = (node.alloc and node.depends) or node.path or {}
	local pathNodes = {}
	for _, n in pairs(path) do pathNodes[n] = true end
	local granted = build.calcsTab.mainEnv and build.calcsTab.mainEnv.grantedPassives
		and build.calcsTab.mainEnv.grantedPassives[node.id]
	local t = now()
	local nodeOut, pathOut
	if node.alloc then
		nodeOut = calcFunc({ removeNodes = { [node] = true } })
		if #path > 1 then pathOut = calcFunc({ removeNodes = pathNodes }) end
	elseif granted then
		nodeOut = calcFunc({ removeNodes = { [node.id] = true } })
	else
		nodeOut = calcFunc({ addNodes = { [node] = true } })
		if #path > 1 then pathOut = calcFunc({ addNodes = pathNodes }) end
	end
	local tt = fakeTooltip()
	local head = node.alloc and "Unallocating this node will give you:"
		or granted and "This node is granted by an item. Removing it will give you:"
		or "Allocating this node will give you:"
	local count = build:AddStatComparesToTooltip(tt, calcBase, nodeOut, head)
	annotate(tt, 1, calcBase, nodeOut)
	if pathOut and not granted then
		local from = #tt.lines + 1
		head = node.alloc and string.format("Unallocating this node and the %d depending on it will give you:", #path - 1)
			or string.format("Allocating this node and the %d leading to it will give you:", #path - 1)
		count = count + build:AddStatComparesToTooltip(tt, calcBase, pathOut, head, #path)
		annotate(tt, from, calcBase, pathOut)
	end
	if count == 0 then
		tt:AddLine(14, string.format("No changes from %s this node%s.", node.alloc and "unallocating" or "allocating",
			#path > 1 and (node.alloc and " or the nodes depending on it" or " or the nodes leading to it") or ""))
		annotate(tt, #tt.lines, calcBase, nodeOut)
	end
	return { mode = node.alloc and "remove" or "add", name = node.dn or node.name or "", type = node.type,
		nodes = math.max(1, #path), lines = tt.lines, tones = tt.tones, stats = tt.stats, values = tt.values,
		labels = tt.labels, notes = tt.notes, count = count, ms = now() - t }
end

function commands.quit()
	send({ event = "bye" })
	os.exit(0)
end

-- Loop ---------------------------------------------------------------------------------------------------

for line in io.stdin:lines() do
	line = line:gsub("\r$", "")
	if line ~= "" then
		local req, _, perr = json.decode(line)
		if type(req) ~= "table" then
			send({ ok = false, error = "bad json: " .. tostring(perr) })
		else
			local fn = commands[req.cmd or ""]
			local t = now()
			if not fn then
				send({ id = req.id, ok = false, error = "unknown command: " .. tostring(req.cmd) })
			else
				local ok, res = xpcall(function() return fn(req) end, function(e)
					return tostring(e) .. "\n" .. debug.traceback("", 2)
				end)
				if ok then
					res = res or {}
					-- A build load leaves the old build's tables behind (hundreds of MB). Free them before the
					-- answer: a collection after it would hold up the first compare that follows (~0.2 s).
					if req.cmd == "character" or req.cmd == "build" then collectgarbage("collect") end
					res.id, res.ok, res.ms = req.id, true, now() - t
					send(res)
				else
					print("command " .. tostring(req.cmd) .. " failed: " .. tostring(res))
					send({ id = req.id, ok = false, error = (tostring(res):match("^[^\n]*")), ms = now() - t })
				end
			end
		end
	end
end
