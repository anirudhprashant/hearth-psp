/* Hearth – Embers officiella bakgrundsbild.
 * Ghost of Tsushima, PlayStation.Blog "Liven up your video calls with these
 * PlayStation-themed backgrounds" (31 aug 2020). Redan beskuren och skalad till
 * 480×272 i res/hearth_wall.jpg; bäddas in i EBOOT:en så att launchern inte
 * behöver några bildfiler på minneskortet. */
	.section .rodata
	.balign 4
	.global hearth_wall_jpg
	.type hearth_wall_jpg, @object
hearth_wall_jpg:
	.incbin "res/hearth_wall.jpg"
	.global hearth_wall_jpg_end
hearth_wall_jpg_end:
	.size hearth_wall_jpg, hearth_wall_jpg_end - hearth_wall_jpg
/* Boreal: utsnitt ur Omarchys remote-canada-bakgrund 8-rainforest-road.jpg
 * (grön skogsväg med dubbla gula linjer), beskuren till 480×272. */
	.balign 4
	.global boreal_wall_jpg
	.type boreal_wall_jpg, @object
boreal_wall_jpg:
	.incbin "res/boreal_wall.jpg"
	.global boreal_wall_jpg_end
boreal_wall_jpg_end:
	.size boreal_wall_jpg, boreal_wall_jpg_end - boreal_wall_jpg
/* Boreal morgon: 11-misty-lake.jpg (480×272) */
	.balign 4
	.global boreal_morning_jpg
	.type boreal_morning_jpg, @object
boreal_morning_jpg:
	.incbin "res/boreal_morning.jpg"
	.global boreal_morning_jpg_end
boreal_morning_jpg_end:
	.size boreal_morning_jpg, boreal_morning_jpg_end - boreal_morning_jpg
/* Boreal kväll: 10-dusk-mountain-lake.jpg (480×272) */
	.balign 4
	.global boreal_evening_jpg
	.type boreal_evening_jpg, @object
boreal_evening_jpg:
	.incbin "res/boreal_evening.jpg"
	.global boreal_evening_jpg_end
boreal_evening_jpg_end:
	.size boreal_evening_jpg, boreal_evening_jpg_end - boreal_evening_jpg
/* Boreal natt / Campfire: 6-snowbound-cabin.jpg (480×272) */
	.balign 4
	.global boreal_night_jpg
	.type boreal_night_jpg, @object
boreal_night_jpg:
	.incbin "res/boreal_night.jpg"
	.global boreal_night_jpg_end
boreal_night_jpg_end:
	.size boreal_night_jpg, boreal_night_jpg_end - boreal_night_jpg
