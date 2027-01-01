function onUpdateDatabase()
	print("> Updating database to version 39 (allow emails as account names)")
	return db.query("ALTER TABLE `accounts` MODIFY `name` varchar(255) NOT NULL")
end
