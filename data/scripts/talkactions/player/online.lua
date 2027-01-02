local talkaction = TalkAction("!online", "/online")

local ONLINE_LIST_CACHE_TTL_SECONDS = 30

local maxPlayersPerMessage = 10
local onlineCache = { ts = 0, count = 0, pages = {} }

local function buildOnlinePages(viewer)
	local players = Game.getPlayers()
	local onlineList = {}

	for _, targetPlayer in ipairs(players) do
		if viewer:canSeeCreature(targetPlayer) then
			table.insert(onlineList, ("%s [%d]"):format(targetPlayer:getName(), targetPlayer:getLevel()))
		end
	end

	local playersOnline = #onlineList
	local pages = {}
	for i = 1, playersOnline, maxPlayersPerMessage do
		local j = math.min(i + maxPlayersPerMessage - 1, playersOnline)
		pages[#pages + 1] = table.concat(onlineList, ", ", i, j) .. "."
	end
	return playersOnline, pages
end

function talkaction.onSay(player, words, param)
	local playersOnline, pages
	local isStaff = player:getGroup():getAccess()
	local now = os.time()

	if not isStaff and ONLINE_LIST_CACHE_TTL_SECONDS > 0 and (now - onlineCache.ts) < ONLINE_LIST_CACHE_TTL_SECONDS and onlineCache.ts > 0 then
		playersOnline = onlineCache.count
		pages = onlineCache.pages
	else
		playersOnline, pages = buildOnlinePages(player)
		if not isStaff and ONLINE_LIST_CACHE_TTL_SECONDS > 0 then
			onlineCache.ts = now
			onlineCache.count = playersOnline
			onlineCache.pages = pages
		end
	end

	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, ("%d players online."):format(playersOnline))
	for i = 1, #pages do
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, pages[i])
	end
	return false
end

talkaction:register()
