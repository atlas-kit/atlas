local cachedBestiary = nil

local function ensureBestiaryCache()
	if cachedBestiary then
		return cachedBestiary
	end
	local list = {}
	for _, class in pairs(Game.getBestiary()) do
		local entries = {}
		for _, monsterType in pairs(class.monsterTypes) do
			local info = monsterType:getBestiaryInfo()
			if info then
				entries[#entries + 1] = {
					key = PlayerStorageKeys.bestiaryKillsBase + info.raceId,
					prowess = info.prowess
				}
			end
		end
		list[#list + 1] = {
			name = class.name,
			total = #entries,
			entries = entries
		}
	end
	cachedBestiary = list
	return cachedBestiary
end

local function getUnlockedBestiary(player, entries)
	local count = 0
	for i = 1, #entries do
		local e = entries[i]
		if player:getStorageValue(e.key) >= e.prowess then
			count = count + 1
		end
	end
	return count
end

local handler = PacketHandler(0xE1)

function handler.onReceive(player)
	local bestiary = ensureBestiaryCache()
	local msg = NetworkMessage()
	msg:addByte(0xD5)
	msg:addU16(#bestiary)
	for i = 1, #bestiary do
		local class = bestiary[i]
		msg:addString(class.name)
		msg:addU16(class.total)
		msg:addU16(getUnlockedBestiary(player, class.entries))
	end

	msg:sendToPlayer(player)
	msg:delete()
end

handler:register()
