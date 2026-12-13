# Portable gameplay modules. Each module is one header with its own test program.
set(modules ai checkpoint collision controls course display dynamics field kart layout opening page player
            race racehud retro session standings)
foreach(name IN LISTS modules)
    add_executable(test_${name} modules/${name}/test.cpp)
    target_compile_options(test_${name} PRIVATE -ffp-contract=off)
    add_test(NAME ${name} COMMAND test_${name})
endforeach()

# Offline replay of recorded gameplay traces through the modules.
add_executable(replay replay.cpp)
target_include_directories(replay PRIVATE modules)
target_compile_options(replay PRIVATE -ffp-contract=off)
