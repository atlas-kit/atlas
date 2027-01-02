local cachedByClass = nil

local function ensureClassCache()
	if cachedByClass then
		return cachedByClass
	end
	local map = {}
	for _, class in pairs(Game.getBestiary()) do
		local list = {}
		for _, monsterType in pairs(class.monsterTypes) do
			local info = monsterType:getBestiaryInfo()
			if info then
				list[#list + 1] = {
					raceId = info.raceId,
					prowess = info.prowess,
					expertise = info.expertise,
					mastery = info.mastery
				}
			end
		end
		map[class.name] = list
	end
	cachedByClass = map
	return cachedByClass
end

local handler = PacketHandler(0xE2)

function handler.onReceive(player, msg)
	local entries = nil
	local className = ""
	if msg:getByte() == 1 then -- search
		entries = {}
		local amount = msg:getU16()
		for i = 1, amount do
			local raceId = msg:getU16()
			local monsterType = MonsterType(raceId)
			if monsterType and player:getBestiaryKills(raceId) > 0 then
				local info = monsterType:getBestiaryInfo()
				if info then
					entries[#entries + 1] = {
						raceId = info.raceId,
						prowess = info.prowess,
						expertise = info.expertise,
						mastery = info.mastery
					}
				end
			end
		end
	else
		className = msg:getString()
		entries = ensureClassCache()[className]
	end

	if not entries or #entries == 0 then
		return
	end

	local response = NetworkMessage()
	response:addByte(0xD6)
	response:addString(className)
	response:addU16(#entries)

	for i = 1, #entries do
		local info = entries[i]
		response:addU16(info.raceId)
		local kills = player:getBestiaryKills(info.raceId)
		if kills == 0 then
			response:addByte(0)
		elseif kills < info.prowess then
			response:addU16(1)
		elseif kills < info.expertise then
			response:addU16(2)
		elseif kills < info.mastery then
			response:addU16(3)
		else
			response:addU16(4)
		end
	end

	response:sendToPlayer(player)
	response:delete()
end

handler:register()
